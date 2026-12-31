"""Offline unit tests for sse2e/menus.py (menu, submenu, and closed-loop popup CDEF) (#3537)."""
from __future__ import annotations

import json
from types import SimpleNamespace

import pytest
from PIL import Image, ImageDraw

from sse2e import driver as driver_mod, menus, session as session_mod, uidump, vnc as vnc_mod


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


def _draw_menu_box(
    img: Image.Image,
    box: tuple[int, int, int, int],
    rows: list[tuple[str, bool]],
    *,
    bg=(221, 221, 221),
    border=(0, 0, 0),
    ink=(0, 0, 0),
    hilite_row: int | None = None,
    hilite_bg=(51, 102, 187),
    hilite_ink=(255, 255, 255),
    row_pitch: int = 18,
    sep_pitch: int = 10,
    platinum_bevels: bool = False,
    drop_shadow: bool = False,
    icons: bool = False,
    swatches: bool = False,
) -> list[tuple[int, int, int, int]]:
    """Render a classic Mac OS menu/popup box onto ``img`` and return each row's y-span.

    ``icons`` draws the 16 px icon column of the live 9.2.2 Apple menu, 2 px between icons.
    ``swatches`` draws the wider color column of Finder's Label pop-up, whose first row has none.
    """
    draw = ImageDraw.Draw(img)
    left, top, right, bottom = box
    draw.rectangle([left, top, right - 1, bottom - 1], fill=bg, outline=border)
    if platinum_bevels and right - left >= 4 and bottom - top >= 4:
        # 1px Classic Mac OS 9 Platinum inner top/left highlight and bottom/right shadow.
        draw.line([(left + 1, top + 1), (right - 2, top + 1)], fill=(255, 255, 255), width=1)
        draw.line([(left + 1, top + 1), (left + 1, bottom - 2)], fill=(255, 255, 255), width=1)
        draw.line([(left + 1, bottom - 2), (right - 2, bottom - 2)], fill=(153, 153, 153), width=1)
        draw.line([(right - 2, top + 1), (right - 2, bottom - 2)], fill=(153, 153, 153), width=1)
    if drop_shadow:
        draw.line([(right, top + 2), (right, bottom)], fill=border, width=1)
        draw.line([(left + 2, bottom), (right, bottom)], fill=border, width=1)

    row_rects: list[tuple[int, int, int, int]] = []
    y = top + 4
    for idx, (label, is_sep) in enumerate(rows):
        if is_sep:
            sep_y = y + sep_pitch // 2
            draw.line([(left + 2, sep_y), (right - 3, sep_y)], fill=(90, 90, 90), width=1)
            if platinum_bevels:
                draw.line([(left + 2, sep_y + 1), (right - 3, sep_y + 1)], fill=(255, 255, 255), width=1)
            row_rects.append((left + 1, sep_y, right - 1, sep_y + 1))
            y += sep_pitch
            continue

        swatch = swatches and idx > 0
        text_x = 43 if swatch else 40 if icons else 16 if swatches else 14
        row_top = y
        row_bot = y + row_pitch
        if hilite_row == idx:
            draw.rectangle([left + 1, row_top, right - 2, row_bot - 1], fill=hilite_bg)
            # Draw glyph-like strokes inside the highlighted band.
            for gx in range(left + text_x, min(right - 12, left + text_x + max(24, len(label) * 6)), 4):
                draw.line([(gx, row_top + 4), (gx, row_bot - 5)], fill=hilite_ink, width=2)
        else:
            # Draw glyph-like strokes (including a 1px dot above stem to exercise dot bridging).
            gy0 = row_top + 3
            gy1 = row_bot - 4
            for gx in range(left + text_x, min(right - 12, left + text_x + max(24, len(label) * 6)), 4):
                draw.point((gx, gy0), fill=ink)
                draw.line([(gx, gy0 + 2), (gx, gy1)], fill=ink, width=2)
        if icons:
            draw.rectangle([left + 18, row_top + 1, left + 33, row_top + 16], fill=(60, 60, 150))
        if swatch:
            draw.rectangle([left + 14, row_top + 1, left + 38, row_bot - 2], fill=(150, 60, 60))
        row_rects.append((left + 1, row_top, right - 1, row_bot))
        y += row_pitch
    return row_rects


class _MenuFakeVnc:
    def __init__(
        self,
        *,
        canvas_size: tuple[int, int] = (640, 480),
        menu_renderer=None,
        submenu_renderer=None,
        popup_renderer=None,
        on_select=None,
    ) -> None:
        self._client = SimpleNamespace(
            protocol=SimpleNamespace(width=canvas_size[0], height=canvas_size[1])
        )
        self._guest_geometry: tuple[int, int] | None = None
        self.events: list[tuple] = []
        self.menu_renderer = menu_renderer
        self.submenu_renderer = submenu_renderer
        self.popup_renderer = popup_renderer
        self.on_select = on_select
        self.joined_capture_enabled = False
        self.button_down = False

    def set_guest_geometry(self, width, height) -> None:
        self._guest_geometry = (int(width), int(height)) if width and height else None

    def canvas_point(self, x: int, y: int) -> tuple[int, int]:
        if self._guest_geometry is None:
            return x, y
        gw, gh = self._guest_geometry
        cw, ch = self._client.protocol.width, self._client.protocol.height
        if (cw, ch) == (gw, gh):
            return x, y
        return (
            vnc_mod.map_display_axis(x, gw, cw),
            vnc_mod.map_display_axis(y, gh, ch),
        )

    def key(self, name: str) -> None:
        self.events.append(("key", name))

    def _render_canvas(self, renderer, *args) -> Image.Image:
        gw, gh = self._guest_geometry or (self._client.protocol.width, self._client.protocol.height)
        guest_img = Image.new("RGB", (gw, gh), (204, 204, 220))
        if renderer is not None:
            renderer(guest_img, *args)
        cw, ch = self._client.protocol.width, self._client.protocol.height
        if (cw, ch) != (gw, gh):
            return guest_img.resize((cw, ch), Image.Resampling.NEAREST)
        return guest_img

    def held_menu_review_select(self, origin_x: int, origin_y: int, path: str, review, *, settle: float = 1.5):
        origin_pt = self.canvas_point(origin_x, origin_y)
        self.button_down = True
        self.events.append(("held_start", origin_x, origin_y, origin_pt, settle))
        try:
            renderer = self.popup_renderer if self.popup_renderer is not None else self.menu_renderer
            img = self._render_canvas(renderer, origin_x, origin_y)
            img.save(path)
            bounds = review(path)
            left, top, right, bottom = bounds
            ix, iy = (left + right) // 2, (top + bottom) // 2
            item_pt = self.canvas_point(ix, iy)
            self.events.append(("held_select", bounds, ix, iy, item_pt))
            if self.on_select is not None:
                self.on_select(ix, iy, bounds)
            self.button_down = False
            return bounds
        finally:
            if self.button_down:
                self.events.append(("held_cancel", origin_x, origin_y, origin_pt))
                self.button_down = False

    def open_menu_and_capture(self, menu_x: int, path: str, *, menu_y: int = 10, settle: float = 1.5) -> None:
        self.canvas_point(menu_x, menu_y)
        self.events.append(("open_menu_capture", menu_x, menu_y))
        img = self._render_canvas(self.menu_renderer, menu_x, menu_y)
        img.save(path)

    def open_submenu_and_capture(
        self, menu_x: int, item_x: int, item_y: int, path: str, *, menu_y: int = 10, settle: float = 1.5
    ) -> None:
        self.canvas_point(menu_x, menu_y)
        self.canvas_point(item_x, item_y)
        self.events.append(("open_submenu_capture", menu_x, menu_y, item_x, item_y))
        img = self._render_canvas(self.submenu_renderer, menu_x, item_x, item_y)
        img.save(path)

    def submenu_select(
        self, menu_x: int, parent_x: int, parent_y: int, item_x: int, item_y: int, *, menu_y: int = 10, settle: float = 1.0
    ) -> None:
        self.canvas_point(menu_x, menu_y)
        self.canvas_point(parent_x, parent_y)
        self.canvas_point(item_x, parent_y)
        self.canvas_point(item_x, item_y)
        self.events.append(("submenu_select", menu_x, menu_y, parent_x, parent_y, item_x, item_y))


def _assert_rows(tmp_path, img, spans, separators, sides, **place) -> None:
    """Every item of the menu drawn on ``img`` is found inside its own row and between its borders."""
    png = tmp_path / "rows.png"
    img.save(png)
    for target in (i for i, sep in enumerate(separators) if not sep):
        left, top, right, bottom = menus._locate_row(
            png, None, separators, target, frame_missing="no frame", rows_mismatch="rows", **place)
        assert (left, right) == (sides[0] + 1, sides[1] - 1), target
        assert spans[target][0] <= top < bottom <= spans[target][1], target


def _menu_snapshot(*, width: int = 640, height: int = 480, with_bounds: bool = True) -> uidump.Snapshot:
    file_menu = {
        "id": 257,
        "enabled": True,
        "title": "File",
        "menuWidth": 130,
        "menuHeight": 90,
        "items": [
            {"index": 1, "enabled": True, "text": "New Folder", "cmdKey": "N"},
            {"index": 2, "enabled": True, "text": "Open", "cmdKey": "O"},
            {"index": 3, "enabled": False, "text": "-"},
            {"index": 4, "enabled": True, "text": "Label", "submenu": 200},
            {"index": 5, "enabled": True, "text": "Page Setup…"},
        ],
    }
    special_menu = {
        "id": 260,
        "enabled": True,
        "title": "Special",
        "menuWidth": 140,
        "menuHeight": 78,
        "items": [
            {"index": 1, "enabled": True, "text": "Empty Trash…"},
            {"index": 2, "enabled": False, "text": "-"},
            {"index": 3, "enabled": True, "text": "Restart"},
            {"index": 4, "enabled": True, "text": "Shut Down "},
        ],
    }
    if with_bounds:
        file_menu["menuLeft"] = 36
        file_menu["menuTitleRight"] = 74
        special_menu["menuLeft"] = 74
        special_menu["menuTitleRight"] = 134

    return uidump.Snapshot({
        "schemaVersion": 1,
        "backend": "A",
        "nonce": "m1",
        "sysVersion": "9.2.2",
        "screen": {"width": width, "height": height, "depth": 32},
        "menuBar": {
            "height": 20,
            **({"lastRight": 134} if with_bounds else {}),
            "menus": [file_menu, special_menu],
            "submenus": [
                {
                    "id": 200,
                    "menuWidth": 110,
                    "menuHeight": 58,
                    "enabled": True,
                    "title": "Label",
                    "items": [
                        {"index": 1, "enabled": True, "text": "None"},
                        {"index": 2, "enabled": True, "text": "Essential"},
                        {"index": 3, "enabled": False, "text": "DisabledTag"},
                    ],
                },
            ],
        },
        "windows": [],
    })


def test_select_menu_cmdkey_fast_path_and_bypass():
    snap = _menu_snapshot()
    vnc = _MenuFakeVnc()
    drv = driver_mod.UiDriver(snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap), vnc=vnc)

    res = menus.select_menu(drv, "File", "Open")
    assert res.method == "shortcut"
    assert res.cmd_key == "O"
    assert vnc.events == [("key", "super-o")]

    # Disabled item fails closed before any VNC call.
    vnc.events.clear()
    snap.menu_bar.menu("File").items[1].enabled = False
    with pytest.raises(menus.MenuSelectionError, match="disabled"):
        menus.select_menu(drv, "File", "Open")
    assert vnc.events == []


def test_select_menu_visual_open_review_and_scaled_geometry():
    snap = _menu_snapshot(width=640, height=480)
    drawn_rows: list[tuple[int, int, int, int]] = []

    def _draw_special(img: Image.Image, _ox: int, _oy: int) -> None:
        nonlocal drawn_rows
        drawn_rows = _draw_menu_box(
            img,
            (74, 20, 74 + 140, 20 + 78),
            [("Empty Trash…", False), ("-", True), ("Restart", False), ("Shut Down ", False)],
        )

    # Guest is 640x480 while VNC canvas is 800x600.
    vnc = _MenuFakeVnc(canvas_size=(800, 600), menu_renderer=_draw_special)
    drv = driver_mod.UiDriver(snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap), vnc=vnc)

    # "Shut Down" matches Finder's "Shut Down " trailing-space item cleanly via held drag.
    res = menus.select_menu(drv, "Special", "Shut Down")
    assert res.method == "held_menu"
    assert res.title_center == (104, 10)  # midpoint of (74, 134) at y=20//2
    assert res.bounds is not None
    r_left, r_top, r_right, r_bottom = drawn_rows[3]
    assert res.bounds[0] == r_left and res.bounds[2] == r_right
    assert r_top <= res.bounds[1] < res.bounds[3] <= r_bottom

    # Verify canvas scaling was applied to origin and target drag point.
    start_ev = vnc.events[0]
    select_ev = vnc.events[1]
    assert start_ev[0] == "held_start"
    assert start_ev[1:3] == (104, 10)
    assert start_ev[3] == (
        vnc_mod.map_display_axis(104, 640, 800),
        vnc_mod.map_display_axis(10, 480, 600),
    )
    target_y = (res.bounds[1] + res.bounds[3]) // 2
    assert r_top <= target_y <= r_bottom
    assert select_ev[0] == "held_select"
    assert select_ev[3] == target_y
    assert select_ev[4] == (
        vnc_mod.map_display_axis(select_ev[2], 640, 800),
        vnc_mod.map_display_axis(target_y, 480, 600),
    )

    # allow_shortcut=False forces held drag even when cmd_key exists.
    def _draw_file(img: Image.Image, _ox: int, _oy: int) -> None:
        _draw_menu_box(
            img,
            (36, 20, 36 + 130, 20 + 90),
            [("New Folder", False), ("Open", False), ("-", True), ("Label", False), ("Page Setup…", False)],
        )

    vnc2 = _MenuFakeVnc(canvas_size=(640, 480), menu_renderer=_draw_file)
    drv2 = driver_mod.UiDriver(snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap), vnc=vnc2)
    res2 = menus.select_menu(drv2, "File", "Open", allow_shortcut=False)
    assert res2.method == "held_menu"
    assert vnc2.events[0][0] == "held_start"


def test_select_menu_cancels_safely_when_menu_not_open_or_bounds_missing(tmp_path):
    snap = _menu_snapshot()
    # Renderer draws blank desktop -> menu frame absent!
    vnc = _MenuFakeVnc(menu_renderer=lambda _img, _ox, _oy: None)
    drv = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap),
        vnc=vnc,
        artifacts_dir=tmp_path,
    )

    with pytest.raises(menus.MenuReviewError, match="not found"):
        menus.select_menu(drv, "Special", "Restart")
    # Button was safely cancelled back at title and released.
    assert vnc.button_down is False
    assert [e[0] for e in vnc.events] == ["held_start", "held_cancel"]
    assert list((tmp_path / "failure-bundles").iterdir())

    # Legacy snapshot without live menuLeft / title_right fails closed before VNC.
    legacy = _menu_snapshot(with_bounds=False)
    vnc_legacy = _MenuFakeVnc()
    drv_legacy = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: legacy), vnc=vnc_legacy
    )
    with pytest.raises(menus.MenuSelectionError, match="lacks live title bounds"):
        menus.select_menu(drv_legacy, "Special", "Restart")
    assert vnc_legacy.events == []


def test_select_submenu_resolves_hierarchical_submenu_and_selects():
    snap = _menu_snapshot()
    parent_rows: list[tuple[int, int, int, int]] = []
    sub_rows: list[tuple[int, int, int, int]] = []

    def _draw_top(img: Image.Image, _ox: int, _oy: int) -> None:
        nonlocal parent_rows
        parent_rows = _draw_menu_box(
            img,
            (36, 20, 36 + 130, 20 + 90),
            [("New Folder", False), ("Open", False), ("-", True), ("Label", False), ("Page Setup…", False)],
        )

    def _draw_sub(img: Image.Image, ox: int, ix: int, iy: int) -> None:
        _draw_top(img, ox, 10)
        nonlocal sub_rows
        p_top = parent_rows[3][1]
        sub_left = 36 + 130 - 2
        sub_rows = _draw_menu_box(
            img,
            (sub_left, p_top, sub_left + 110, p_top + 58),
            [("None", False), ("Essential", False), ("DisabledTag", False)],
        )

    vnc = _MenuFakeVnc(menu_renderer=_draw_top, submenu_renderer=_draw_sub)
    drv = driver_mod.UiDriver(snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap), vnc=vnc)

    res = menus.select_submenu(drv, "File", "Label", "Essential")
    assert res.method == "held_submenu"
    assert res.submenu == "Label"
    assert res.parent_bounds is not None and res.bounds is not None
    assert res.parent_bounds[0] == parent_rows[3][0] and res.parent_bounds[2] == parent_rows[3][2]
    assert parent_rows[3][1] <= res.parent_bounds[1] < res.parent_bounds[3] <= parent_rows[3][3]
    assert res.bounds[0] == sub_rows[1][0] and res.bounds[2] == sub_rows[1][2]
    assert sub_rows[1][1] <= res.bounds[1] < res.bounds[3] <= sub_rows[1][3]
    assert [e[0] for e in vnc.events] == [
        "open_menu_capture",
        "open_submenu_capture",
        "submenu_select",
    ]
    sub_ev = vnc.events[2]
    assert sub_ev[1:3] == (55, 10)  # File title center
    assert sub_ev[3:5] == ((res.parent_bounds[0] + res.parent_bounds[2]) // 2, (res.parent_bounds[1] + res.parent_bounds[3]) // 2)
    assert sub_ev[5:7] == ((res.bounds[0] + res.bounds[2]) // 2, (res.bounds[1] + res.bounds[3]) // 2)

    # Disabled submenu item refuses before VNC.
    vnc.events.clear()
    with pytest.raises(menus.MenuSelectionError, match="disabled"):
        menus.select_submenu(drv, "File", "Label", "DisabledTag")
    assert vnc.events == []


def _popup_snapshot(selected_index: int, *, state: str = "available", reason: str | None = None) -> uidump.Snapshot:
    choices = [
        {"index": 1, "label": "Blue", "enabled": True},
        {"index": 2, "label": "Gold", "enabled": True},
        {"index": 3, "label": "Green", "enabled": True},
        {"index": 4, "label": "Other…", "enabled": False},
    ]
    selected_label = choices[selected_index - 1]["label"] if state == "available" else None
    popup_dict = (
        {
            "state": "available",
            "menuID": 42,
            "selectedIndex": selected_index,
            "selectedLabel": selected_label,
            "menuWidth": 130,
            "menuHeight": 82,
            "items": choices,
        }
        if state == "available"
        else {"state": "unavailable", "reason": reason or "menu-id-mismatch"}
    )
    return uidump.Snapshot({
        "schemaVersion": 1,
        "backend": "A",
        "nonce": f"p-{selected_index}",
        "sysVersion": "9.2.2",
        "screen": {"width": 640, "height": 480, "depth": 32},
        "modalActive": False,
        "frontWindowIndex": 0,
        "windows": [
            {
                "index": 0,
                "title": "Appearance",
                "windowClass": "document",
                "isDialog": False,
                "active": True,
                "visible": True,
                "collapsed": False,
                "contentBounds": {"left": 40, "top": 40, "right": 500, "bottom": 400},
                "structBounds": {"left": 40, "top": 40, "right": 500, "bottom": 400},
                "items": [
                    {
                        "index": 5,
                        "type": "popupMenu",
                        "text": "Highlight Color:",
                        "enabled": True,
                        "hidden": False,
                        "actionable": True,
                        "rect": {"left": 180, "top": 120, "right": 310, "bottom": 140},
                        "popup": popup_dict,
                    }
                ],
            }
        ],
    })


def test_select_popup_closed_loop_with_highlighted_current_row_and_retry(tmp_path):
    clock = _FakeClock()
    # Start at index 1 ("Blue"). Attempt 1 lands at index 2 ("Gold") -> closed-loop retry
    # reads live selected_index=2, re-opens popup, drags to index 3 ("Green"), and converges!
    current_state = {"idx": 1, "attempt": 0}
    popup_rows_seen: list[list[tuple[int, int, int, int]]] = []

    def _draw_popup(img: Image.Image, _cx: int, _cy: int) -> None:
        # Classic Popup CDEF aligns the currently selected row vertically with item.rect.center (y=130).
        sel = current_state["idx"]
        top = 130 - (sel - 1) * 18 - 13
        rows = _draw_menu_box(
            img,
            (180, top, 180 + 130, top + 82),
            [("Blue", False), ("Gold", False), ("Green", False), ("Other…", False)],
            hilite_row=sel - 1,
        )
        popup_rows_seen.append(rows)

    def _on_select(_ix: int, _iy: int, _bounds: tuple[int, int, int, int]) -> None:
        current_state["attempt"] += 1
        # Simulate attempt 1 landing one row short (index 2), attempt 2 landing accurately (index 3).
        current_state["idx"] = 2 if current_state["attempt"] == 1 else 3

    vnc = _MenuFakeVnc(popup_renderer=_draw_popup, on_select=_on_select)
    drv = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(
            snapshot=lambda timeout=5.0: _popup_snapshot(current_state["idx"])
        ),
        vnc=vnc,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )

    res = menus.select_popup(drv, "Green", window_title="Appearance", max_attempts=3)
    assert res.converged is True
    assert res.already_selected is False
    assert res.selected_index == 3 and res.selected_label == "Green"
    assert res.attempts == 2
    assert len(popup_rows_seen) == 2

    # Already-selected returns immediately with 0 VNC calls.
    vnc.events.clear()
    res_same = menus.select_popup(drv, "Green", window_title="Appearance")
    assert res_same.already_selected is True and res_same.attempts == 0
    assert vnc.events == []


def test_select_popup_refuses_unavailable_disabled_and_nonconvergent(tmp_path):
    clock = _FakeClock()
    # Unavailable popup inventory refuses before VNC.
    unavail = _popup_snapshot(1, state="unavailable", reason="menu-id-mismatch")
    vnc = _MenuFakeVnc()
    drv_unavail = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: unavail), vnc=vnc
    )
    with pytest.raises(menus.PopupSelectionError, match="menu-id-mismatch"):
        menus.select_popup(drv_unavail, "Green")
    assert vnc.events == []

    # Disabled choice refuses before VNC.
    avail = _popup_snapshot(1)
    drv_avail = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: avail), vnc=vnc
    )
    with pytest.raises(menus.PopupSelectionError, match="disabled"):
        menus.select_popup(drv_avail, "Other…")
    assert vnc.events == []

    # Non-convergent readback fails closed and writes a failure bundle.
    def _draw_static_popup(img: Image.Image, _cx: int, _cy: int) -> None:
        _draw_menu_box(
            img,
            (180, 117, 310, 199),
            [("Blue", False), ("Gold", False), ("Green", False), ("Other…", False)],
            hilite_row=0,
        )

    vnc_stuck = _MenuFakeVnc(popup_renderer=_draw_static_popup)
    drv_stuck = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: avail),
        vnc=vnc_stuck,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    with pytest.raises(menus.PopupSelectionError, match="did not converge"):
        menus.select_popup(drv_stuck, "Green", max_attempts=2, readback_timeout=0.5, readback_poll=0.1)
    assert list((tmp_path / "failure-bundles").iterdir())


def test_platinum_bevels_not_misclassified_as_separators(tmp_path):
    """R1 Critical 1: 1px #FFFFFF/#999999 Platinum inner bevels must not become 'sep' bands."""
    # Popup box with Platinum bevels and no real separators (matches R1 repro geometry).
    img = Image.new("RGB", (640, 480), (204, 204, 220))
    box = (180, 117, 310, 199)
    row_rects = _draw_menu_box(
        img,
        box,
        [("Blue", False), ("Gold", False), ("Green", False), ("Other…", False)],
        hilite_row=0,
        platinum_bevels=True,
    )
    png_path = tmp_path / "platinum-popup.png"
    img.save(png_path)

    snap = _popup_snapshot(1)
    popup_item = snap.front_window().items[0]
    target = popup_item.popup.items[2]  # "Green"
    bounds = menus.locate_popup_choice_bounds(png_path, popup_item, target)
    assert row_rects[2][1] <= bounds[1] < bounds[3] <= row_rects[2][3]

    # Also verify a Platinum-beveled menu WITH an etched middle separator.
    snap_menu = _menu_snapshot(width=640, height=480)
    special = snap_menu.menu_bar.menu("Special")
    assert special is not None
    img_menu = Image.new("RGB", (640, 480), (204, 204, 220))
    menu_rows = _draw_menu_box(
        img_menu,
        (74, 20, 74 + 140, 20 + 78),
        [("Empty Trash…", False), ("-", True), ("Restart", False), ("Shut Down ", False)],
        platinum_bevels=True,
    )
    menu_png = tmp_path / "platinum-menu.png"
    img_menu.save(menu_png)
    m_bounds = menus.locate_menu_item_bounds(menu_png, special, special.items[3], bar_height=20)
    assert menu_rows[3][1] <= m_bounds[1] < m_bounds[3] <= menu_rows[3][3]


def test_menubar_shared_divider_and_right_edge_clamped_menu(tmp_path):
    """R1 Major 2: shared y=bar_height-1 divider and >64px right-edge clamped menus."""
    # Scenario A: Shared full-width divider at y=19 with Platinum menu dropping from y=19.
    snap = _menu_snapshot(width=640, height=480)
    drawn_rows: list[tuple[int, int, int, int]] = []

    def _draw_shared_menubar(img: Image.Image, _ox: int, _oy: int) -> None:
        nonlocal drawn_rows
        draw = ImageDraw.Draw(img)
        draw.rectangle([0, 0, 639, 18], fill=(221, 221, 221))
        draw.line([(0, 19), (639, 19)], fill=(0, 0, 0), width=1)
        drawn_rows = _draw_menu_box(
            img,
            (74, 19, 74 + 140, 19 + 79),
            [("Empty Trash…", False), ("-", True), ("Restart", False), ("Shut Down ", False)],
            platinum_bevels=True,
            drop_shadow=True,
        )

    vnc = _MenuFakeVnc(canvas_size=(640, 480), menu_renderer=_draw_shared_menubar)
    drv = driver_mod.UiDriver(snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap), vnc=vnc)
    res = menus.select_menu(drv, "Special", "Restart")
    assert res.method == "held_menu"
    assert res.bounds is not None
    assert drawn_rows[2][1] <= res.bounds[1] < res.bounds[3] <= drawn_rows[2][3]

    # The frame is also found on a shared divider when the guest reports no menu width.
    probe_img = Image.new("RGB", (640, 480), (204, 204, 220))
    _draw_shared_menubar(probe_img, 104, 10)
    _assert_rows(tmp_path, probe_img, [r[1::2] for r in drawn_rows], [False, True, False, False],
                 (74, 214), mode="menubar", expected_left=74)

    # Scenario B: Right-edge clamped menu (expected_left=580, actual_left=476, shift=104px > 64px).
    help_snap = uidump.Snapshot({
        "schemaVersion": 1,
        "backend": "A",
        "nonce": "help1",
        "sysVersion": "9.2.2",
        "screen": {"width": 640, "height": 480, "depth": 32},
        "menuBar": {
            "height": 20,
            "lastRight": 630,
            "menus": [
                {
                    "id": 265,
                    "enabled": True,
                    "title": "Help",
                    "menuLeft": 580,
                    "menuTitleRight": 630,
                    "menuWidth": 160,
                    "menuHeight": 60,
                    "items": [
                        {"index": 1, "enabled": True, "text": "About Balloon Help"},
                        {"index": 2, "enabled": True, "text": "Show Balloons"},
                    ],
                }
            ],
            "submenus": [],
        },
        "windows": [],
    })
    clamped_rows: list[tuple[int, int, int, int]] = []

    def _draw_clamped_help(img: Image.Image, _ox: int, _oy: int) -> None:
        nonlocal clamped_rows
        draw = ImageDraw.Draw(img)
        draw.rectangle([0, 0, 639, 18], fill=(221, 221, 221))
        draw.line([(0, 19), (639, 19)], fill=(0, 0, 0), width=1)
        clamped_rows = _draw_menu_box(
            img,
            (476, 19, 476 + 160, 19 + 60),
            [("About Balloon Help", False), ("Show Balloons", False)],
            platinum_bevels=True,
        )

    vnc_help = _MenuFakeVnc(canvas_size=(640, 480), menu_renderer=_draw_clamped_help)
    drv_help = driver_mod.UiDriver(
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: help_snap), vnc=vnc_help
    )
    res_help = menus.select_menu(drv_help, "Help", "Show Balloons")
    assert res_help.method == "held_menu"
    assert res_help.bounds is not None
    assert clamped_rows[1][1] <= res_help.bounds[1] < res_help.bounds[3] <= clamped_rows[1][3]


def test_popup_with_wide_left_label_rect(tmp_path):
    """R1 Major 3: Item.rect spanning [label_left, popup_right] must not clip x_max or anchor."""
    for rect_bounds, box_left, menu_width in (
        # Label 110px + popup 130px -> rect=(40, 120, 280, 140), popup at [150, 280].
        ({"left": 40, "top": 120, "right": 280, "bottom": 140}, 150, 130),
        # Label 200px + popup 100px -> rect.center[0]=170 is left of popup box [220, 320].
        ({"left": 20, "top": 120, "right": 320, "bottom": 140}, 220, 100),
    ):
        clock = _FakeClock()
        state = {"idx": 1}

        def _make_snap(idx: int, rb=rect_bounds, mw=menu_width) -> uidump.Snapshot:
            snap = _popup_snapshot(idx)
            item_raw = snap.raw["windows"][0]["items"][0]
            item_raw["rect"] = dict(rb)
            item_raw["popup"]["menuWidth"] = mw
            return uidump.Snapshot(snap.raw)

        def _draw_labeled_popup(img: Image.Image, _cx: int, _cy: int, bl=box_left, mw=menu_width) -> None:
            _draw_menu_box(
                img,
                (bl, 117, bl + mw, 199),
                [("Blue", False), ("Gold", False), ("Green", False), ("Other…", False)],
                hilite_row=state["idx"] - 1,
                platinum_bevels=True,
            )

        vnc = _MenuFakeVnc(
            popup_renderer=_draw_labeled_popup,
            on_select=lambda _ix, _iy, _b: state.__setitem__("idx", 3),
        )
        drv = driver_mod.UiDriver(
            snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: _make_snap(state["idx"])),
            vnc=vnc,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
        res = menus.select_popup(drv, "Green", window_title="Appearance")
        assert res.converged is True
        assert res.selected_index == 3 and res.bounds is not None
        assert res.bounds[0] >= box_left and res.bounds[2] <= box_left + menu_width


def test_menus_preserve_unmeasured_verdict_on_lifecycle_lease_error(tmp_path):
    """R1 Minor 5: LifecycleLeaseError inside menus.py must record verdict_class='UNMEASURED'."""

    class _RefusingSession:
        def __init__(self) -> None:
            self.artifacts_dir = tmp_path
            self.lease_identity = {"emu_pid": 999, "start": "1", "rundir": "/tmp/r"}

        def verify(self, *, require_live: bool = True) -> None:
            del require_live
            raise session_mod.LifecycleLeaseExited("emulator exited mid-menu")

        def action(self, cb):
            self.verify()
            return cb()

        def log_text(self) -> str:
            return ""

        def is_running(self) -> bool:
            return False

    # 1) Held menu VNC call raises LifecycleLeaseExited.
    snap = _menu_snapshot()
    vnc = _MenuFakeVnc(menu_renderer=lambda _img, _ox, _oy: None)
    drv_menu = driver_mod.UiDriver(
        session=_RefusingSession(),
        snapshot_transport=SimpleNamespace(snapshot=lambda timeout=5.0: snap),
        vnc=vnc,
        artifacts_dir=tmp_path,
    )
    with pytest.raises(session_mod.LifecycleLeaseExited):
        menus.select_menu(drv_menu, "Special", "Restart", snapshot=snap)

    # 2) Submenu VNC call raises LifecycleLeaseExited.
    with pytest.raises(session_mod.LifecycleLeaseExited):
        menus.select_submenu(drv_menu, "File", "Label", "Essential", snapshot=snap)

    # 3) Popup VNC call raises LifecycleLeaseExited.
    pop_snap = _popup_snapshot(1)
    with pytest.raises(session_mod.LifecycleLeaseExited):
        menus.select_popup(drv_menu, "Green", snapshot=pop_snap)

    bundles = sorted((tmp_path / "failure-bundles").iterdir())
    assert len(bundles) == 3
    for bundle_dir in bundles:
        meta = json.loads((bundle_dir / "bundle.json").read_text())
        assert meta["verdict_class"] == "UNMEASURED"


def test_duplicate_cmd_key_refuses_shortcut_and_uses_held_menu_and_submenu():
    snap = _menu_snapshot()
    # Add another menu binding 'n' case-insensitively and a colliding 'O' on the submenu.
    snap.raw["menuBar"]["menus"].append({
        "id": 261,
        "enabled": True,
        "title": "Edit",
        "menuLeft": 134,
        "menuTitleRight": 180,
        "menuWidth": 120,
        "menuHeight": 60,
        "items": [{"index": 1, "enabled": True, "text": "Note", "cmdKey": "n"}],
    })
    snap.raw["menuBar"]["menus"][0]["items"][0]["cmdKey"] = "N"
    snap.raw["menuBar"]["submenus"][0]["items"][0]["cmdKey"] = "O"
    colliding = uidump.Snapshot(snap.raw)

    calls: list[str] = []

    class _VncWithReviews(_MenuFakeVnc):
        def held_menu_review_select(self, origin_x, origin_y, path, review, *, settle=1.5):
            del origin_x, origin_y, path, review, settle
            calls.append("held_menu")
            return (40, 22, 160, 40)

        def open_menu_and_capture(self, menu_x, path, *, menu_y=10, settle=1.5):
            del menu_x, path, menu_y, settle
            calls.append("open_menu_capture")

        def open_submenu_and_capture(self, menu_x, item_x, item_y, path, *, menu_y=10, settle=1.5):
            del menu_x, item_x, item_y, path, menu_y, settle
            calls.append("open_submenu_capture")

        def submenu_select(self, menu_x, parent_x, parent_y, item_x, item_y, *, menu_y=10, settle=1.0):
            del menu_x, parent_x, parent_y, item_x, item_y, menu_y, settle
            calls.append("submenu_select")

    vnc = _VncWithReviews()
    res_menu = menus.select_menu(
        vnc,
        "File",
        "New Folder",
        snapshot=colliding,
        review=lambda _p: (40, 22, 160, 40),
    )
    assert res_menu.method == "held_menu"
    assert ("key", "super-n") not in vnc.events

    res_sub = menus.select_submenu(
        vnc,
        "File",
        "Label",
        "Essential",
        snapshot=colliding,
        parent_review=lambda _p: (40, 68, 160, 86),
        submenu_review=lambda _p: (162, 68, 250, 86),
    )
    assert res_sub.method == "held_submenu"
    assert ("key", "super-o") not in vnc.events

    # An item marked disabled still collides: the key itself can make the application enable it.
    colliding.raw["menuBar"]["menus"][-1]["items"][0]["enabled"] = False
    res_marked = menus.select_menu(vnc, "File", "New Folder", snapshot=uidump.Snapshot(colliding.raw),
                                   review=lambda _p: (40, 22, 160, 40))
    assert res_marked.method == "held_menu"

    # Unique when the colliding menu is disabled -> shortcut fast path remains enabled.
    colliding.raw["menuBar"]["menus"][-1]["enabled"] = False
    unique_snap = uidump.Snapshot(colliding.raw)
    res_unique = menus.select_menu(vnc, "File", "New Folder", snapshot=unique_snap)
    assert res_unique.method == "shortcut"
    assert ("key", "super-n") in vnc.events


def test_menu_frame_survives_cursor_gap_decoy_submenu_icon_and_right_drop_shadow(tmp_path):
    img = Image.new("RGB", (640, 480), (204, 204, 220))
    draw = ImageDraw.Draw(img)
    # Full-width shared menubar bottom border at y=19.
    draw.line([(0, 19), (639, 19)], fill=(0, 0, 0), width=1)
    # Decoy Finder document window on the left with overlapping border column near 222.
    draw.rectangle([7, 19, 222, 240], fill=(245, 245, 245), outline=(0, 0, 0))
    # Actual Tools menu at x=(228..480) with expected_width=None and a 1px drop shadow.
    rows = _draw_menu_box(
        img,
        (228, 19, 480, 232),
        [("Alarm Clock", False), ("Console", False), ("-", True), ("Quit Item", False)],
        platinum_bevels=True,
        drop_shadow=True,
    )
    # Cursor arrow interrupting the top border row y=19 around expected_left=228.
    draw.line([(235, 19), (247, 19)], fill=(255, 255, 255), width=1)

    _assert_rows(tmp_path, img, [r[1::2] for r in rows], [False, False, True, False], (228, 480),
                 mode="menubar", expected_left=228)

    # Submenu touching an adjacent dark desktop icon box along y=51.
    sub_img = Image.new("RGB", (640, 480), (204, 204, 220))
    sub_draw = ImageDraw.Draw(sub_img)
    rows = _draw_menu_box(
        sub_img,
        (475, 51, 597, 149),
        [("Effects…", False), ("Encoders…", False), ("Visuals…", False)],
        platinum_bevels=True,
        drop_shadow=True,
    )
    sub_draw.rectangle([597, 51, 636, 95], fill=(60, 60, 60), outline=(0, 0, 0))
    _assert_rows(tmp_path, sub_img, [r[1::2] for r in rows], [False] * 3, (475, 597),
                 mode="submenu", expected_width=122, expected_height=98, anchor=(228, 54, 480, 65))


def test_long_labels_are_items_and_solid_and_dotted_rules_are_separators(tmp_path):
    img = Image.new("RGB", (340, 180), (204, 204, 220))
    draw = ImageDraw.Draw(img)
    box = (40, 19, 280, 128)
    draw.rectangle([box[0], box[1], box[2] - 1, box[3] - 1], fill=(221, 221, 221), outline=(0, 0, 0))

    # Item 1: long label with wide horizontal bar scanline (>45% body width, gaps between glyphs).
    for y_row in range(25, 36):
        if y_row in (28, 29):
            for x0 in range(58, 260, 18):
                draw.line([(x0, y_row), (x0 + 11, y_row)], fill=(0, 0, 0), width=1)
        else:
            for x0 in range(58, 260, 18):
                draw.line([(x0, y_row), (x0 + 2, y_row)], fill=(0, 0, 0), width=1)

    # Separator 1: solid Platinum rule + white bevel inside body.
    draw.line([(42, 43), (277, 43)], fill=(110, 110, 110), width=1)
    draw.line([(42, 44), (277, 44)], fill=(255, 255, 255), width=1)

    # Item 2: normal short text item.
    for x0 in range(58, 128, 5):
        draw.line([(x0, 52), (x0, 62)], fill=(0, 0, 0), width=2)

    # Separator 2: uniform 50%-duty dotted rule spanning across margin and body.
    for x in range(42, 278, 2):
        draw.point((x, 70), fill=(90, 90, 90))

    # Item 3: normal short text item.
    for x0 in range(58, 140, 5):
        draw.line([(x0, 80), (x0, 90)], fill=(0, 0, 0), width=2)

    _assert_rows(tmp_path, img, [(19, 43), (43, 44), (45, 70), (70, 71), (72, 128)],
                 [False, True, False, True, False], (40, 280), mode="menubar", expected_left=40)


def test_the_inner_border_wins_over_a_full_height_right_drop_shadow(tmp_path):
    # Regression guard: when a 1px dark right drop shadow extends up to y_top so top_runs
    # includes (left, true_right + 1), both menubar and popup modes must choose true_right.
    img = Image.new("RGB", (640, 480), (204, 204, 220))
    draw = ImageDraw.Draw(img)
    rows = _draw_menu_box(
        img,
        (220, 19, 360, 120),
        [("Open", False), ("Close", False)],
        platinum_bevels=True,
        drop_shadow=True,
    )
    # Extend the 1px right drop shadow up to y=19 so top_runs spans [220, 361).
    draw.line([(360, 19), (360, 120)], fill=(0, 0, 0), width=1)
    _assert_rows(tmp_path, img, [r[1::2] for r in rows], [False] * 2, (220, 360),
                 mode="menubar", expected_left=220)

    pop_img = Image.new("RGB", (640, 480), (204, 204, 220))
    pop_draw = ImageDraw.Draw(pop_img)
    rows = _draw_menu_box(
        pop_img,
        (180, 140, 320, 230),
        [("Default", False), ("Custom", False)],
        platinum_bevels=True,
        drop_shadow=True,
    )
    pop_draw.line([(320, 140), (320, 230)], fill=(0, 0, 0), width=1)
    _assert_rows(tmp_path, pop_img, [r[1::2] for r in rows], [False] * 2, (180, 320), mode="popup",
                 expected_left=180, expected_width=140, expected_height=90, anchor=(180, 180, 320, 200))


def test_a_menu_of_unknown_height_stops_above_a_dark_overlapping_window(tmp_path):
    """Do not extend an unknown-height menu across a dark overlapping window below y_bot."""
    img = Image.new("RGB", (640, 480), (204, 204, 220))
    draw = ImageDraw.Draw(img)
    # Skinned floating window behind and extending below the menu (silver bevel + dark matte body).
    draw.rectangle([10, 30, 334, 170], fill=(54, 54, 54))
    draw.rectangle([10, 130, 334, 135], fill=(165, 165, 165))
    # Shared menubar bottom border at y=19.
    draw.line([(0, 19), (639, 19)], fill=(0, 0, 0), width=1)
    # Menu overlapping the skinned window with unknown height (menuHeight=-1), dark sep + drop shadow.
    rows = _draw_menu_box(
        img,
        (109, 19, 271, 129),
        [("Pause", False), ("Stop", False), ("-", True), ("Mute", False), ("Eject", False)],
        platinum_bevels=True,
        drop_shadow=True,
    )
    # Reproduce drop shadow opening left border edge at y=129 before silver bezel y=130..133.
    img.putpixel((109, 129), (237, 237, 237))

    _assert_rows(tmp_path, img, [r[1::2] for r in rows], [False, False, True, False, False],
                 (109, 271), mode="menubar", expected_left=110)
