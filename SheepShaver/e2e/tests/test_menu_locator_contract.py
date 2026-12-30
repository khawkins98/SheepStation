"""Hold the Python and Rust menu locators to one set of answers (#343).

``menu-locator-contract-v1`` stores drawn frames and the row each must resolve to, or null for
a refusal. ``driver/menu.rs`` reads the same files. Regenerate after a deliberate change with
``python tests/test_menu_locator_contract.py`` and review every bounds that moves.
"""
from __future__ import annotations

import json
import os
import random
import sys
import time
from pathlib import Path

import pytest
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from sse2e import menus, shared_driver  # noqa: E402

FIXTURES = Path(__file__).with_name("fixtures") / "menu-locator-contract-v1"


def _locate(case: dict, png: Path):
    try:
        return list(menus._locate_row(
            png, tuple(case["guest"]), case["separators"], case["target"],
            frame_missing="frame", rows_mismatch="rows", mode=case["mode"],
            expected_left=case["left"], expected_width=case["width"],
            expected_height=case["height"], anchor=tuple(case["anchor"]) if case["anchor"] else None,
        ))
    except menus.MenuReviewError as exc:
        return "frame-not-found" if str(exc) == "frame" else "rows-mismatch"


def _assert_right(got, case: dict, rows: list, name: str) -> None:
    """An answer must be inside the row that was drawn for the target, whoever gave it."""
    if isinstance(got, list):
        assert rows, f"{name}: found a row in a closed menu"
        _, top, _, bottom = rows[case["target"]]
        assert top <= got[1] and got[3] <= bottom, f"{name}: {got} is outside row {top}..{bottom}"


def make_case(rng: random.Random, mode: str, kind: str) -> tuple[dict, Image.Image, list]:
    """Draw one frame and return the case, the image and the box drawn for each expected row.

    ``extra-row`` adds a row at the end and the ``inserted`` kinds add one anywhere, as when an
    application changed its menu after the snapshot. ``wide-control`` and ``swatches`` are the
    pop-ups of Finder's Get Info: the first is narrower than the control it opens over.
    """
    from test_menus import _draw_menu_box

    seps = [False]
    for _ in range(rng.randint(2, 13)):
        seps.append(not seps[-1] and rng.random() < 0.25)
    seps[-1] = False
    body = sum(10 if s else 18 for s in seps)
    w, h = rng.randint(120 if kind.startswith("icons") else 90, 230), body + 8 + rng.choice((0, 0, 4, 10))
    icons = kind.startswith("icons")
    guest = (640, 480)
    anchor = None
    if mode == "menubar":
        left, top = rng.randint(8, 380), 20
    elif mode == "submenu":
        anchor = [rng.randint(20, 120), rng.randint(40, 120), 0, 0]
        anchor[2], anchor[3] = anchor[0] + 130, anchor[1] + 18
        left, top = anchor[2] - 2, anchor[1]
    else:
        left, top = rng.randint(20, 380), rng.randint(40, 120)
        row = rng.randrange(1, 4)
        anchor = [left, top + row * 12, left + w, top + row * 12 + 20]
    image = Image.new("RGB", guest, (204, 204, 220))
    if kind in POPUP_KINDS:
        seps = [False] * len(seps)
        h, row = 14 * len(seps) + 8, 0
        anchor = [left, top, left + w + rng.randint(17, 60), top + 20]
        ImageDraw.Draw(image).rectangle(
            [anchor[0], top, anchor[2] - 1, top + 19], fill=(221, 221, 221), outline=(0, 0, 0))
    if kind == "window-below":
        image.paste((34, 34, 34), (max(0, left - 30), top + h + 1, min(640, left + w + 60), 480))
    drawn, added = list(seps), None
    if kind in ("extra-row", "swatches-extra") or kind.endswith("inserted"):
        added = len(seps) if kind.startswith("extra") else rng.randint(0, len(seps))
        drawn.insert(added, False)
    rows = []
    if kind != "closed":
        extra = 0 if added is None else 14 if kind in POPUP_KINDS else 18
        h += extra
        live = [i for i, s in enumerate(drawn) if not s]
        rows = _draw_menu_box(
            image, (left, top, left + w, top + h),
            [("None" if kind.startswith("swatches") and i == 0 else f"Item name {i}"[: rng.randint(4, 11)], s)
             for i, s in enumerate(drawn)],
            platinum_bevels=rng.random() < 0.5, drop_shadow=rng.random() < 0.5, icons=icons,
            hilite_row=rng.choice(live) if kind in POPUP_KINDS else rng.choice(live) if rng.random() < 0.3 else None,
            swatches=kind.startswith("swatches"), row_pitch=14 if kind in POPUP_KINDS else 18,
        )
        if added is not None:
            del rows[added]
    if kind == "scaled":
        image = image.resize((800, 600), Image.Resampling.NEAREST)
    unmeasured = kind == "unmeasured"
    case = {
        "mode": mode, "guest": list(guest), "left": None if mode == "submenu" else left,
        "anchor": anchor, "width": -1 if unmeasured else w, "height": -1 if unmeasured else h,
        "separators": seps, "target": rng.choice([i for i, s in enumerate(seps) if not s]),
    }
    return case, image, rows


KINDS = ("plain", "closed", "extra-row", "unmeasured", "window-below", "scaled", "icons", "inserted",
         "icons-inserted")
POPUP_KINDS = ("wide-control", "swatches", "swatches-extra")


def _kinds(mode: str) -> tuple[str, ...]:
    return KINDS + POPUP_KINDS if mode == "popup" else KINDS


def _cases() -> list[dict]:
    return json.loads((FIXTURES / "cases.json").read_text())["cases"]


@pytest.mark.parametrize("case", [] if __name__ == "__main__" else _cases(), ids=lambda c: c["name"])
def test_python_locator_matches_contract(case, monkeypatch):
    monkeypatch.delenv(shared_driver.ENV, raising=False)
    assert _locate(case, FIXTURES / case["png"]) == (case["bounds"] or case["refused"])


def _random_case(seed: int) -> tuple[dict, Image.Image, list]:
    mode = ("menubar", "submenu", "popup")[seed % 3]
    return make_case(random.Random(seed), mode, _kinds(mode)[seed // 3 % len(_kinds(mode))])


def test_python_locator_never_picks_a_wrong_row(tmp_path, monkeypatch):
    """Agreement between the two copies is not enough: both could be wrong."""
    monkeypatch.delenv(shared_driver.ENV, raising=False)
    start, count = map(int, os.environ.get("NS_LOCATOR_FUZZ", "0:54").split(":"))
    outcomes = set()
    for seed in range(start, start + count):
        case, image, rows = _random_case(seed)
        image.save(tmp_path / "frame.png")
        got = _locate(case, tmp_path / "frame.png")
        _assert_right(got, case, rows, f"seed {seed}")
        outcomes.add(isinstance(got, list))
    assert outcomes == {True, False}, "both outcomes must be exercised"


@pytest.mark.parametrize("pitch, lines, size", [(3, 0, 160), (8, 8, -1), (8, 8, 160), (16, 16, -1)])
def test_a_patterned_screen_does_not_hang_the_search(tmp_path, monkeypatch, pitch, lines, size):
    """Both copies must stop early: the mouse button is held down while they look."""
    image = Image.new("RGB", (640, 480), (221, 221, 221))
    draw = ImageDraw.Draw(image)
    for x in range(0, 640, pitch):
        draw.line([(x, 0), (x, 479)], fill=(0, 0, 0))
    for y in range(0, 480, lines or 480):
        draw.line([(0, y), (639, y)], fill=(0, 0, 0))
    image.save(tmp_path / "frame.png")
    case = {"mode": "popup", "guest": [640, 480], "left": 200, "anchor": [200, 200, 360, 220],
            "width": size, "height": size, "separators": [False] * 9, "target": 4}
    lib = os.environ.get(shared_driver.ENV)
    monkeypatch.delenv(shared_driver.ENV, raising=False)
    started = time.monotonic()
    got = _locate(case, tmp_path / "frame.png")
    assert isinstance(got, str), got
    assert time.monotonic() - started < 60
    if lib:
        monkeypatch.setenv(shared_driver.ENV, lib)
        started = time.monotonic()
        assert _locate(case, tmp_path / "frame.png") == got
        assert time.monotonic() - started < 2


@pytest.mark.parametrize("icons", [False, True])
@pytest.mark.parametrize("expected, labels, drawn", [
    # "Go" ends left of the label column, so it vanishes when icons are skipped.
    ([False] * 3, ["Go", "Open File", "New Thing", "Close All"], [False] * 4),
    # A row was removed and a separator added: the counts still agree.
    ([False, False, True, False], ["Open", "", "Close", "Quit"], [False, True, False, False]),
])
def test_a_menu_that_changed_shape_is_refused(tmp_path, monkeypatch, expected, labels, drawn, icons):
    from test_menus import _draw_menu_box

    monkeypatch.delenv(shared_driver.ENV, raising=False)
    h = sum(10 if s else 18 for s in drawn) + 8
    image = Image.new("RGB", (640, 480), (204, 204, 220))
    _draw_menu_box(image, (40, 20, 200, 20 + h), list(zip(labels, drawn)), icons=icons)
    image.save(tmp_path / "frame.png")
    case = {"mode": "menubar", "guest": [640, 480], "left": 40, "anchor": None, "width": 160,
            "height": h, "separators": expected}
    for target in [i for i, sep in enumerate(expected) if not sep][1:]:
        got = _locate({**case, "target": target}, tmp_path / "frame.png")
        assert got == "rows-mismatch", (target, got)


@pytest.mark.skipif(not shared_driver.enabled(), reason=f"{shared_driver.ENV} not set: UNMEASURED")
def test_shared_driver_matches_python_on_random_frames(tmp_path, monkeypatch):
    lib = os.environ[shared_driver.ENV]
    found = refused = 0
    start, count = map(int, os.environ.get("NS_LOCATOR_FUZZ", "0:120").split(":"))
    for seed in range(start, start + count):
        case, image, rows = _random_case(seed)
        png = tmp_path / "frame.png"
        image.save(png)
        monkeypatch.setenv(shared_driver.ENV, lib)
        rust = _locate(case, png)
        monkeypatch.delenv(shared_driver.ENV)
        assert rust == _locate(case, png), f"seed {seed}: {case}"
        _assert_right(rust, case, rows, f"seed {seed}")
        found, refused = found + isinstance(rust, list), refused + isinstance(rust, str)
    assert found and refused, "both outcomes must be exercised"


def test_a_named_library_that_cannot_load_is_an_error(monkeypatch, tmp_path):
    monkeypatch.setenv(shared_driver.ENV, str(tmp_path / "absent.dylib"))
    with pytest.raises(shared_driver.SharedDriverError):
        shared_driver.call("locate_menu_row")


def test_an_unreadable_frame_is_an_error_not_a_refusal(tmp_path, monkeypatch):
    """A broken capture says nothing about the guest, so it must not read as "menu not open"."""
    bad = tmp_path / "frame.png"
    bad.write_bytes(b"not a png")
    case = _cases()[0]
    if shared_driver.enabled():
        with pytest.raises(shared_driver.SharedDriverError):
            _locate(case, bad)
    monkeypatch.setattr(shared_driver, "enabled", lambda: True)
    monkeypatch.setattr(shared_driver, "call",
                        lambda *_a, **_k: {"refused": "bad-image", "message": "truncated"})
    with pytest.raises(shared_driver.SharedDriverError):
        _locate(case, bad)


def _regenerate() -> None:
    os.environ.pop(shared_driver.ENV, None)
    FIXTURES.mkdir(exist_ok=True)
    cases = []
    for m, mode in enumerate(("menubar", "submenu", "popup")):
        for k, kind in enumerate(_kinds(mode)):
            for n in range(2):
                case, image, rows = make_case(random.Random(1000 * m + 10 * k + n), mode, kind)
                name = f"{mode}-{kind}-{n}"
                image.save(FIXTURES / f"{name}.png", optimize=True)
                got = _locate(case, FIXTURES / f"{name}.png")
                # The recorded answer must be right, not merely what Python said.
                _assert_right(got, case, rows, name)
                refused = got if isinstance(got, str) else None
                if refused and kind not in ("closed", "extra-row", "inserted", "icons-inserted", "swatches-extra"):
                    print("note: refused", name)
                cases.append({"name": name, "png": f"{name}.png", **case,
                              "bounds": None if refused else got, "refused": refused})
    text = ",\n".join("  " + json.dumps(c) for c in cases)
    (FIXTURES / "cases.json").write_text(
        '{"contract_id": "menu-locator-contract-v1", "cases": [\n' + text + "\n]}\n")
    print(len(cases), "cases,", sum(c["bounds"] is None for c in cases), "refusals")


if __name__ == "__main__":
    _regenerate()
