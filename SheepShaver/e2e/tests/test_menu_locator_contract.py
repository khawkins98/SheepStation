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
from pathlib import Path

import pytest
from PIL import Image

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
    except menus.MenuReviewError:
        return None


def make_case(rng: random.Random, mode: str, kind: str) -> tuple[dict, Image.Image, list]:
    """Draw one frame. ``kind``: plain, closed, extra-row, unmeasured, window-below, scaled
    or icons."""
    from test_menus import _draw_menu_box

    seps = [False]
    for _ in range(rng.randint(2, 13)):
        seps.append(not seps[-1] and rng.random() < 0.25)
    seps[-1] = False
    body = sum(10 if s else 18 for s in seps)
    w, h = rng.randint(120 if kind == "icons" else 90, 230), body + 8 + rng.choice((0, 0, 4, 10))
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
    if kind == "window-below":
        image.paste((34, 34, 34), (max(0, left - 30), top + h + 1, min(640, left + w + 60), 480))
    drawn = seps + [False] if kind == "extra-row" else seps
    rows = []
    if kind != "closed":
        extra = 18 if kind == "extra-row" else 0
        h += extra
        live = [i for i, s in enumerate(drawn) if not s]
        rows = _draw_menu_box(
            image, (left, top, left + w, top + h),
            [(f"Item name {i}"[: rng.randint(4, 11)], s) for i, s in enumerate(drawn)],
            platinum_bevels=rng.random() < 0.5, drop_shadow=rng.random() < 0.5, icons=kind == "icons",
            hilite_row=rng.choice(live) if rng.random() < 0.3 else None,
        )
    if kind == "scaled":
        image = image.resize((800, 600), Image.Resampling.NEAREST)
    unmeasured = kind == "unmeasured"
    case = {
        "mode": mode, "guest": list(guest), "left": None if mode == "submenu" else left,
        "anchor": anchor, "width": -1 if unmeasured else w, "height": -1 if unmeasured else h,
        "separators": seps, "target": rng.choice([i for i, s in enumerate(seps) if not s]),
    }
    return case, image, rows


KINDS = ("plain", "closed", "extra-row", "unmeasured", "window-below", "scaled", "icons")


def _cases() -> list[dict]:
    return json.loads((FIXTURES / "cases.json").read_text())["cases"]


@pytest.mark.parametrize("case", [] if __name__ == "__main__" else _cases(), ids=lambda c: c["name"])
def test_python_locator_matches_contract(case, monkeypatch):
    monkeypatch.delenv(shared_driver.ENV, raising=False)
    assert _locate(case, FIXTURES / case["png"]) == case["bounds"]


@pytest.mark.skipif(not shared_driver.enabled(), reason=f"{shared_driver.ENV} not set: UNMEASURED")
def test_shared_driver_matches_python_on_random_frames(tmp_path, monkeypatch):
    lib = os.environ[shared_driver.ENV]
    found = refused = 0
    start, count = map(int, os.environ.get("NS_LOCATOR_FUZZ", "0:120").split(":"))
    for seed in range(start, start + count):
        rng = random.Random(seed)
        case, image, _ = make_case(
            rng, ("menubar", "submenu", "popup")[seed % 3], KINDS[seed // 3 % len(KINDS)])
        png = tmp_path / "frame.png"
        image.save(png)
        monkeypatch.setenv(shared_driver.ENV, lib)
        rust = _locate(case, png)
        monkeypatch.delenv(shared_driver.ENV)
        assert rust == _locate(case, png), f"seed {seed}: {case}"
        found, refused = found + (rust is not None), refused + (rust is None)
    assert found and refused, "both outcomes must be exercised"


def test_a_named_library_that_cannot_load_is_an_error(monkeypatch, tmp_path):
    monkeypatch.setenv(shared_driver.ENV, str(tmp_path / "absent.dylib"))
    with pytest.raises(shared_driver.SharedDriverError):
        shared_driver.call("locate_menu_row")


def _regenerate() -> None:
    os.environ.pop(shared_driver.ENV, None)
    FIXTURES.mkdir(exist_ok=True)
    cases = []
    for m, mode in enumerate(("menubar", "submenu", "popup")):
        for k, kind in enumerate(KINDS):
            for n in range(2):
                case, image, rows = make_case(random.Random(1000 * m + 10 * k + n), mode, kind)
                name = f"{mode}-{kind}-{n}"
                image.save(FIXTURES / f"{name}.png", optimize=True)
                bounds = _locate(case, FIXTURES / f"{name}.png")
                if bounds:
                    # The recorded answer must be right, not merely what Python said.
                    top, bottom = rows[case["target"]][1], rows[case["target"]][3]
                    assert top <= (bounds[1] + bounds[3]) // 2 < bottom, (name, bounds, rows)
                elif kind not in ("closed", "extra-row"):
                    print("note: refused", name)
                cases.append({"name": name, "png": f"{name}.png", **case, "bounds": bounds})
    text = ",\n".join("  " + json.dumps(c) for c in cases)
    (FIXTURES / "cases.json").write_text(
        '{"contract_id": "menu-locator-contract-v1", "cases": [\n' + text + "\n]}\n")
    print(len(cases), "cases,", sum(c["bounds"] is None for c in cases), "refusals")


if __name__ == "__main__":
    _regenerate()
