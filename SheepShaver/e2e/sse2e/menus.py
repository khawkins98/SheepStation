"""Layer-3 semantic menu, submenu, and closed-loop popup CDEF drivers.

Strictly obeys ``ARCHITECTURE.md`` §1, §5 and ``MENUBAR-READ-SPEC.md``:
  - Imports only Layer 1/2 modules (``failure_bundle``, ``guards``, ``uidump``,
    ``vnc``, ``waits``) plus stdlib and Pillow. Never imports ``driver``,
    ``finder``, ``file_dialog``, ``journey``, or any ``run_*.py`` script.
  - Uses ``MenuItem.cmd_key`` fast path only when ``0x20 < ord(cmd_key) < 0x7F``
    and enabled, when the caller allows shortcuts.
  - Otherwise computes live title hit coordinates from ``Menu.left`` and
    ``Menu.title_right`` (or ``menus[i+1].left`` / ``MenuBar.last_right``),
    syncs guest geometry via ``uidump.sync_guest_geometry()``, inspects open
    menu frames visually while button 1 is held (never blind Y-index math),
    and cancels safely at the menu title on any failure.
  - Drives classic Popup CDEFs closed-loop via ``Item.rect``,
    ``Item.popup`` (``PopupInventory``), open-frame row detection, and live
    snapshot readback convergence.
"""
from __future__ import annotations

import inspect
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Sequence

from PIL import Image

from . import failure_bundle, guards, session as session_mod, shared_driver, uidump, waits


class MenuSelectionError(RuntimeError):
    """Failed to locate or select a menu, submenu, or popup item."""


class MenuReviewError(MenuSelectionError):
    """Open menu frame did not match expected structure or could not be reviewed."""


class PopupSelectionError(MenuSelectionError):
    """Failed to converge a classic Popup CDEF to the requested selection."""


@dataclass(frozen=True)
class MenuSelectionResult:
    """Structured outcome from ``select_menu`` or ``select_submenu``."""

    method: str  # "shortcut" | "held_menu" | "held_submenu"
    menu: str
    item: str
    submenu: str | None = None
    cmd_key: str | None = None
    title_center: tuple[int, int] | None = None
    bounds: tuple[int, int, int, int] | None = None
    parent_bounds: tuple[int, int, int, int] | None = None


@dataclass(frozen=True)
class PopupSelectionResult:
    """Structured outcome from ``select_popup``."""

    menu_id: int | None
    selected_index: int
    selected_label: str
    attempts: int
    already_selected: bool
    bounds: tuple[int, int, int, int] | None = None
    converged: bool = True


# ---------------------------------------------------------------------------
# Driver / session adaptation helpers (without importing sse2e.driver)
# ---------------------------------------------------------------------------


def _resolve_vnc(driver: Any, vnc: Any = None) -> Any:
    if vnc is not None:
        return vnc
    if hasattr(driver, "vnc"):
        return driver.vnc
    return driver


def _resolve_snapshot_fn(driver: Any, snapshot_fn: Callable[..., uidump.Snapshot] | None = None):
    if snapshot_fn is not None:
        return snapshot_fn
    if hasattr(driver, "snapshot") and callable(driver.snapshot):
        return driver.snapshot
    raise ValueError("driver must provide .snapshot() or an explicit snapshot_fn")


def _take_snapshot(
    driver: Any,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    *,
    enforce_guards: bool = False,
) -> uidump.Snapshot:
    fn = _resolve_snapshot_fn(driver, snapshot_fn)
    try:
        sig = inspect.signature(fn)
        if "enforce_guards" in sig.parameters:
            return fn(enforce_guards=enforce_guards)
    except (TypeError, ValueError):
        pass
    return fn()


def _sync_geometry(vnc: Any, snap: uidump.Snapshot) -> None:
    uidump.sync_guest_geometry(vnc, snap)


def _guest_size_from_snapshot(snap: uidump.Snapshot) -> tuple[int, int] | None:
    raw = getattr(snap, "raw", None)
    if not isinstance(raw, dict):
        return None
    screen = raw.get("screen")
    if not isinstance(screen, dict):
        return None
    w, h = screen.get("width"), screen.get("height")
    if isinstance(w, int) and isinstance(h, int) and w > 0 and h > 0:
        return (w, h)
    return None


def _run_vnc_action(driver: Any, callback: Callable[[], Any]) -> Any:
    run_action = getattr(driver, "_run_lease_action", None)
    if callable(run_action):
        try:
            return run_action(callback, is_vnc_call=True)
        except TypeError:
            return run_action(callback)
    verify = getattr(driver, "verify_lease", None)
    if callable(verify):
        verify()
        try:
            return callback()
        finally:
            verify()
    return callback()


def _send_key(driver: Any, vnc: Any, key_name: str) -> None:
    if hasattr(driver, "key") and callable(driver.key):
        driver.key(key_name)
    else:
        _run_vnc_action(driver, lambda: vnc.key(key_name))


def _verdict_for_exc(exc: BaseException) -> str:
    return "UNMEASURED" if isinstance(exc, session_mod.LifecycleLeaseError) else "FAIL"


def _capture_failure(
    driver: Any,
    step: str,
    reason: str,
    *,
    verdict_class: str = "FAIL",
    snapshot: uidump.Snapshot | None = None,
    screenshot_path: Path | str | None = None,
) -> failure_bundle.FailureBundle | None:
    if getattr(driver, "capture_bundle_on_failure", True) is False:
        return None
    cap = getattr(driver, "capture_failure", None)
    if callable(cap):
        try:
            try:
                return cap(
                    step,
                    reason,
                    verdict_class=verdict_class,
                    snapshot=snapshot,
                    screenshot_path=screenshot_path,
                )
            except TypeError:
                return cap(step, reason, snapshot=snapshot, screenshot_path=screenshot_path)
        except Exception:
            return None
    artifacts_dir = getattr(driver, "artifacts_dir", None)
    if artifacts_dir is None:
        return None
    try:
        return failure_bundle.capture_failure_bundle(
            artifacts_dir,
            step=step,
            reason=reason,
            verdict_class=verdict_class,
            session=getattr(driver, "session", None),
            vnc=_resolve_vnc(driver),
            snapshot=snapshot,
            screenshot_path=screenshot_path,
        )
    except Exception:
        return None


def _call_custom_review(
    review: Callable[..., tuple[int, int, int, int]],
    path: str,
    menu_or_popup: Any,
    target: Any,
) -> tuple[int, int, int, int]:
    try:
        params = [
            p for p in inspect.signature(review).parameters.values()
            if p.kind in (
                inspect.Parameter.POSITIONAL_ONLY,
                inspect.Parameter.POSITIONAL_OR_KEYWORD,
                inspect.Parameter.VAR_POSITIONAL,
            )
        ]
        if any(p.kind == inspect.Parameter.VAR_POSITIONAL for p in params) or len(params) >= 3:
            return review(path, menu_or_popup, target)
        if len(params) == 2:
            return review(path, target)
    except (TypeError, ValueError):
        pass
    return review(path)


# ---------------------------------------------------------------------------
# Metadata resolution helpers
# ---------------------------------------------------------------------------


def _find_menu(menu_bar: uidump.MenuBar, name: str) -> uidump.Menu:
    found = menu_bar.menu(name)
    if found is None:
        titles = [m.title for m in menu_bar.menus]
        raise MenuSelectionError(f"menu {name!r} not found in menu bar; menus={titles}")
    if not found.enabled:
        raise MenuSelectionError(f"menu {found.title!r} is disabled (enableFlags bit 0 = 0)")
    return found


def _find_menu_item(menu: uidump.Menu, item_name: str) -> uidump.MenuItem:
    exact = [it for it in menu.items if it.text == item_name]
    if len(exact) == 1:
        return exact[0]
    if len(exact) > 1:
        raise MenuSelectionError(f"menu item {item_name!r} is ambiguous in {menu.title!r}")

    target_norm = item_name.strip()
    norm = [
        it for it in menu.items
        if not it.is_separator and it.text.lstrip("\x00").strip() == target_norm
    ]
    if len(norm) == 1:
        return norm[0]
    if len(norm) > 1:
        raise MenuSelectionError(f"menu item {item_name!r} is ambiguous in {menu.title!r}")

    available = [it.text for it in menu.items if not it.is_separator]
    raise MenuSelectionError(
        f"menu item {item_name!r} not found in {menu.title!r}; items={available}"
    )


def _valid_shortcut(item: uidump.MenuItem) -> str | None:
    if item.submenu is not None:
        return None
    key = item.cmd_key
    if not isinstance(key, str) or len(key) != 1:
        return None
    code = ord(key)
    if not (0x20 < code < 0x7F):
        return None
    return key


def _shortcut_combo(cmd_key: str) -> str:
    return f"super-{cmd_key.lower()}"


def _is_unique_shortcut(menu_bar: uidump.MenuBar, shortcut: str) -> bool:
    """Return True iff ``shortcut`` matches at most one enabled item in ``menu_bar``.

    Bare ``Cmd-<key>`` dispatches case-insensitively across the live ``MenuBar``
    and collides when two enabled items share the same letter. Does not model
    modifier-qualified shortcuts (Option/Shift) or unlisted dynamic items.
    """
    target = shortcut.lower()
    hits = 0
    for candidate_menu in (*menu_bar.menus, *menu_bar.submenus):
        if not candidate_menu.enabled:
            continue
        for candidate in candidate_menu.items:
            if not candidate.enabled:
                continue
            cand_key = _valid_shortcut(candidate)
            if cand_key is not None and cand_key.lower() == target:
                hits += 1
                if hits > 1:
                    return False
    return True


def _menu_title_target(menu_bar: uidump.MenuBar, menu: uidump.Menu) -> tuple[int, int]:
    bounds = menu_bar.title_bounds_for(menu)
    if bounds is None:
        raise MenuSelectionError(
            f"menu {menu.title!r} lacks live title bounds "
            f"(left={menu.left!r}, title_right={menu_bar.menu_title_right(menu)!r})"
        )
    return bounds.center


# ---------------------------------------------------------------------------
# Visual open-menu & popup-menu row detection (never blind Y-index math)
# ---------------------------------------------------------------------------


def _is_border_dark(pixel: tuple[int, int, int]) -> bool:
    return max(pixel) <= 105


def _is_light_bg(pixel: tuple[int, int, int]) -> bool:
    return min(pixel) >= 140


def _pixel_diff(a: tuple[int, int, int], b: tuple[int, int, int]) -> int:
    return max(abs(a[0] - b[0]), abs(a[1] - b[1]), abs(a[2] - b[2]))


def _open_guest_rgb(
    path: str | Path,
    guest_size: tuple[int, int] | None = None,
) -> Image.Image:
    with Image.open(path) as opened:
        rgb = opened.convert("RGB")
    if guest_size is not None and guest_size != rgb.size:
        rgb = rgb.resize(guest_size, Image.Resampling.NEAREST)
    return rgb


def _dark_runs_on_row(
    pixels: Any,
    y: int,
    x_start: int,
    x_end: int,
    min_width: int,
) -> list[tuple[int, int]]:
    runs: list[tuple[int, int]] = []
    start = -1
    for x in range(x_start, x_end):
        if _is_border_dark(pixels[x, y]):
            if start < 0:
                start = x
        elif start >= 0:
            if x - start >= min_width:
                runs.append((start, x))
            start = -1
    if start >= 0 and x_end - start >= min_width:
        runs.append((start, x_end))
    return runs


def _vertical_edge_fraction(
    pixels: Any,
    x: int,
    y_top: int,
    y_bottom: int,
) -> float:
    span = y_bottom - y_top + 1
    if span <= 0:
        return 0.0
    hits = sum(1 for y in range(y_top, y_bottom + 1) if _is_border_dark(pixels[x, y]))
    return hits / span


# Limits on the search for a menu's frame. Real menus need under 1000 tries; a screen full of
# stripes or a grid offers millions, and the mouse button is held down meanwhile.
_MAX_FRAMES = 20_000
_MAX_BORDERS = 64


def _menubar_vertical_spans(
    pixels: Any,
    y_top: int,
    run_left: int,
    run_right: int,
    h: int,
    min_w: int,
    exp_h: int | None,
) -> list[tuple[int, int]]:
    """Split a wide menubar divider run using vertical left/right menu borders below ``y_top``."""
    probe_y0 = y_top + 1
    probe_span = min(11, exp_h - 2) if (exp_h is not None and exp_h > 4) else 11
    probe_y1 = min(h - 1, y_top + probe_span)
    if probe_y1 < probe_y0:
        return []

    vert_cols = [
        x
        for x in range(run_left, run_right)
        if _vertical_edge_fraction(pixels, x, probe_y0, probe_y1) >= 0.80
    ]
    if len(vert_cols) < 2:
        return []

    clusters: list[tuple[int, int]] = []
    c_start = vert_cols[0]
    c_end = vert_cols[0]
    for x in vert_cols[1:]:
        if x == c_end + 1:
            c_end = x
        else:
            clusters.append((c_start, c_end))
            c_start = x
            c_end = x
    clusters.append((c_start, c_end))
    if len(clusters) > _MAX_BORDERS:
        return []

    # For adjacent border+shadow columns (e.g. right border at x and 1px shadow at x+1),
    # the innermost column of a cluster is c_end on the left and c_start on the right.
    left_cands = [end for _start, end in clusters]
    right_cands = [start + 1 for start, _end in clusters]
    spans: list[tuple[int, int]] = []
    for left in left_cands:
        for right_excl in right_cands:
            if right_excl - left >= min_w:
                spans.append((left, right_excl))
    return spans


def _find_menu_box(
    image: Image.Image,
    *,
    mode: str,
    expected_left: int | None = None,
    expected_width: int | None = None,
    expected_height: int | None = None,
    bar_height: int = 20,
    anchor_point: tuple[int, int] | None = None,
    anchor_rect: tuple[int, int, int, int] | None = None,
    parent_bounds: tuple[int, int, int, int] | None = None,
) -> tuple[int, int, int, int] | None:
    """Locate the drawn dark-bordered menu rectangle in guest pixel coordinates."""
    w, h = image.size
    pixels = image.load()
    exp_w = expected_width if (expected_width is not None and expected_width > 0) else None
    exp_h = expected_height if (expected_height is not None and expected_height > 0) else None
    min_w = max(24, exp_w - 24) if exp_w is not None else 24

    if mode == "menubar":
        y_top_min = max(0, bar_height - 4)
        y_top_max = min(h - 12, bar_height + 10)
        if expected_left is not None:
            if exp_w is not None:
                max_box_w = exp_w + max(28, exp_w // 2)
                x_min = max(0, min(expected_left - 64, w - max_box_w - 64))
                x_max = min(w, expected_left + max_box_w + 64)
            else:
                # Without expected_width, bound left search near expected_left so left-side
                # document windows are excluded; cap right-edge clamping at 360px wide
                # (widest un-hinted right-aligned menu assumed <= 360px).
                x_max = min(w, expected_left + 320 + 64)
                x_min = max(0, min(expected_left - 64, max(0, w - 360)))
        else:
            x_min = 0
            x_max = w
    elif mode == "submenu":
        if parent_bounds is None:
            return None
        p_left, p_top, p_right, _p_bottom = parent_bounds
        y_top_min = max(0, p_top - (exp_h or 240))
        y_top_max = min(h - 12, p_top + 16)
        x_min = max(0, p_left - (exp_w or 260) - 24)
        x_max = min(w, p_right + (exp_w or 260) + 24)
    elif mode == "popup":
        if anchor_rect is not None:
            a_left, a_top, a_right, a_bottom = anchor_rect
            if anchor_point is None:
                anchor_point = ((a_left + a_right) // 2, (a_top + a_bottom) // 2)
            ax, ay = anchor_point
            y_top_min = max(0, min(ay, h - 12) - (exp_h or h))
            y_top_max = min(ay, h - 12)
            x_min = max(
                0,
                min(
                    a_left - 48,
                    a_right - (exp_w or 0) - 48,
                    (expected_left - 48) if expected_left is not None else ax - 240,
                ),
            )
            x_max = min(
                w,
                max(
                    a_right + 48,
                    a_left + (exp_w or 280) + 48,
                    ax + (exp_w or 280) + 48,
                    (expected_left if expected_left is not None else ax) + (exp_w or 280) + 48,
                ),
            )
        else:
            if anchor_point is None:
                return None
            ax, ay = anchor_point
            y_top_min = max(0, min(ay, h - 12) - (exp_h or h))
            y_top_max = min(ay, h - 12)
            x_min = max(0, (expected_left - 48) if expected_left is not None else max(0, ax - 240))
            x_max = min(
                w,
                max(
                    ax + (exp_w or 280) + 48,
                    (expected_left if expected_left is not None else ax) + (exp_w or 280) + 48,
                ),
            )
    else:
        raise ValueError(f"unknown menu box mode {mode!r}")

    if x_max - x_min < min_w or y_top_max < y_top_min:
        return None

    best: tuple[float, tuple[int, int, int, int]] | None = None
    checked = 0
    dark_lines: dict[int, int] = {}
    for y_top in range(y_top_min, y_top_max + 1):
        top_runs = _dark_runs_on_row(pixels, y_top, x_min, x_max, min_w)
        candidates: list[tuple[int, int]] = []
        seen_spans: set[tuple[int, int]] = set()
        for run_left, run_right in top_runs:
            run_w = run_right - run_left
            direct_ok = exp_w is None or abs(run_w - exp_w) <= max(28, exp_w // 2)
            if direct_ok and (run_left, run_right) not in seen_spans:
                seen_spans.add((run_left, run_right))
                candidates.append((run_left, run_right))
            probe_y0 = y_top + 1
            probe_y1 = min(h - 1, y_top + 6)
            if (
                mode in ("menubar", "submenu", "popup")
                and run_w > 24
                and run_right - 1 - run_left >= min_w
                and probe_y1 >= probe_y0
                and _vertical_edge_fraction(pixels, run_right - 2, probe_y0, probe_y1) >= 0.80
                and (run_left, run_right - 1) not in seen_spans
            ):
                # When a 1px right drop shadow reaches y_top, also emit the inner border
                # candidate so the right_border-1 penalty breaks the tie across all modes.
                seen_spans.add((run_left, run_right - 1))
                candidates.append((run_left, run_right - 1))
            # A pop-up's top edge can run on into the control it covers.
            if mode in ("menubar", "submenu", "popup"):
                needs_split = mode == "popup" or not direct_ok or (
                    probe_y1 >= probe_y0
                    and (
                        _vertical_edge_fraction(pixels, run_left, probe_y0, probe_y1) < 0.80
                        or _vertical_edge_fraction(pixels, run_right - 1, probe_y0, probe_y1) < 0.80
                    )
                )
                if needs_split:
                    for span in _menubar_vertical_spans(
                        pixels, y_top, run_left, run_right, h, min_w, exp_h
                    ):
                        if span not in seen_spans:
                            seen_spans.add(span)
                            candidates.append(span)

        # When the mouse pointer or an adjacent icon breaks or bridges top-border
        # segments, no single contiguous dark run matches [left, right_excl). Sweep
        # vertical edge columns across [x_min, x_max) when y_top has dark border pixels
        # and admit spans whose top border is still predominantly present.
        if mode in ("menubar", "submenu") and _dark_runs_on_row(pixels, y_top, x_min, x_max, 8):
            for span in _menubar_vertical_spans(
                pixels, y_top, x_min, x_max, h, min_w, exp_h
            ):
                if span in seen_spans:
                    continue
                s_left, s_right = span
                s_w = s_right - s_left
                if exp_w is not None and abs(s_w - exp_w) > max(28, exp_w // 2):
                    continue
                dark_top = sum(
                    1 for x in range(s_left, s_right) if _is_border_dark(pixels[x, y_top])
                )
                if dark_top / s_w < 0.70:
                    continue
                seen_spans.add(span)
                candidates.append(span)

        for left, right_excl in candidates:
            box_w = right_excl - left
            if exp_w is not None and abs(box_w - exp_w) > max(28, exp_w // 2):
                continue
            if mode == "popup":
                if anchor_rect is not None:
                    a_left, _a_top, a_right, _a_bottom = anchor_rect
                    if right_excl <= a_left - 16 or left >= a_right + 16:
                        continue
                elif anchor_point is not None:
                    ax, _ay = anchor_point
                    if not (left <= ax < right_excl):
                        continue
            if mode == "submenu" and parent_bounds is not None:
                p_left, _pt, p_right, _pb = parent_bounds
                near_right = abs(left - p_right) <= 18
                near_left = abs(right_excl - p_left) <= 18
                if not (near_right or near_left):
                    continue

            right_border = right_excl - 1
            y_bot_min = y_top + 12
            y_bot_max = h - 1
            if mode == "popup" and anchor_point is not None:
                y_bot_min = max(y_bot_min, anchor_point[1])
            if exp_h is not None:
                y_bot_min = max(y_bot_min, y_top + max(12, exp_h - 28))
                y_bot_max = min(y_bot_max, y_top + exp_h + 28)

            for y_bot in range(y_bot_min, y_bot_max + 1):
                # Too little ink on the whole line for a bottom edge.
                if y_bot not in dark_lines:
                    dark_lines[y_bot] = sum(
                        1 for x in range(x_min, x_max) if _is_border_dark(pixels[x, y_bot]))
                if dark_lines[y_bot] < 0.85 * box_w:
                    continue
                checked += 1
                if checked > _MAX_FRAMES:
                    return None
                # Require horizontal dark line across the matching span on bottom edge.
                dark_bot = sum(1 for x in range(left, right_excl) if _is_border_dark(pixels[x, y_bot]))
                if dark_bot / box_w < 0.85:
                    continue
                if _vertical_edge_fraction(pixels, left, y_top, y_bot) < 0.80:
                    continue
                if _vertical_edge_fraction(pixels, right_border, y_top, y_bot) < 0.80:
                    continue
                # Also verify the bottom tail of both vertical edges so a horizontal
                # background window line below the menu cannot extend the box when
                # menuHeight is unknown (-1 -> exp_h is None).
                tail_top = max(y_top, y_bot - 8)
                if _vertical_edge_fraction(pixels, left, tail_top, y_bot) < 0.75:
                    continue
                if _vertical_edge_fraction(pixels, right_border, tail_top, y_bot) < 0.75:
                    continue

                # Check interior light background plausibility (allow 1 highlighted row).
                sample_ys = range(y_top + 2, y_bot - 1, max(1, (y_bot - y_top) // 12))
                sample_xs = range(left + 2, right_excl - 1, max(1, box_w // 12))
                total = light = 0
                for sy in sample_ys:
                    for sx in sample_xs:
                        total += 1
                        if _is_light_bg(pixels[sx, sy]):
                            light += 1
                if total == 0 or light / total < 0.40:
                    continue

                # Reject dark overlapping window bodies below/inside the box: even a
                # highlighted menu item is <= ~18px tall, never >= 22 consecutive
                # rows lacking light menu background.
                if y_bot - y_top >= 26:
                    nonlight_run = 0
                    slab_too_tall = False
                    for sy in range(y_top + 2, y_bot):
                        row_light = sum(1 for sx in sample_xs if _is_light_bg(pixels[sx, sy]))
                        if row_light / len(sample_xs) < 0.25:
                            nonlight_run += 1
                            if nonlight_run >= 22:
                                slab_too_tall = True
                                break
                        else:
                            nonlight_run = 0
                    if slab_too_tall:
                        continue

                corners_dark = (
                    _is_border_dark(pixels[left, y_bot])
                    and _is_border_dark(pixels[right_border, y_bot])
                )
                box = (left, y_top, right_excl, y_bot + 1)
                penalty = 0.0
                if exp_w is not None:
                    penalty += abs(box_w - exp_w)
                if exp_h is not None:
                    penalty += abs((y_bot + 1 - y_top) - exp_h)
                else:
                    # Without exp_h, prefer the full outer border over internal separators.
                    penalty -= 0.05 * (y_bot - y_top)
                if not corners_dark:
                    # Penalize offset drop-shadow rows that do not anchor both box corners.
                    penalty += 10.0
                if (
                    box_w > 24
                    and right_border - 1 > left + 2
                    and _vertical_edge_fraction(pixels, right_border - 1, y_top, y_bot) >= 0.80
                ):
                    # Penalize an outer 1px drop shadow column when right_border - 1 is itself
                    # a dark vertical menu border (bounded to box_w > 24 and right_border - 1 > left + 2
                    # so thin widgets stay exempt; assumes inner Platinum bevels are light > 105).
                    penalty += 10.0
                if expected_left is not None:
                    penalty += 0.5 * abs(left - expected_left)
                if mode == "menubar":
                    penalty += 0.5 * abs(y_top - bar_height)
                elif mode == "submenu" and parent_bounds is not None:
                    penalty += 0.25 * abs(y_top - parent_bounds[1])

                if best is None or penalty < best[0]:
                    best = (penalty, box)

                # When menuHeight is unknown, an internal dark separator keeps both
                # vertical borders unbroken on the rows directly below it, whereas the
                # real menu bottom ends the frame (typically leaving the outer-left
                # column light for >=2 rows right below y_bot). Stop extending y_bot
                # past a closed bottom border so an overlapping dark window below cannot
                # masquerade as a taller menu. Does not protect a cursor overlapping
                # a vertical border precisely below an internal separator.
                if (
                    exp_h is None
                    and corners_dark
                    and y_bot + 2 < h
                    and (
                        (
                            not _is_border_dark(pixels[left, y_bot + 1])
                            and not _is_border_dark(pixels[left, y_bot + 2])
                        )
                        or (
                            not _is_border_dark(pixels[right_border, y_bot + 1])
                            and not _is_border_dark(pixels[right_border, y_bot + 2])
                        )
                    )
                ):
                    break

    return best[1] if best is not None else None


def _estimate_menu_bg(
    pixels: Any,
    inner_left: int,
    inner_top: int,
    inner_right: int,
    inner_bottom: int,
) -> tuple[int, int, int]:
    samples: list[tuple[int, int, int]] = []
    step_x = max(1, (inner_right - inner_left) // 24)
    y_start = inner_top + 1 if (inner_bottom - inner_top) >= 8 else inner_top
    y_end = inner_bottom - 1 if (inner_bottom - inner_top) >= 8 else inner_bottom
    for y in range(y_start, y_end):
        for x in range(inner_left + 1, max(inner_left + 2, inner_right - 1), step_x):
            rgb = pixels[x, y]
            if _is_light_bg(rgb):
                samples.append(rgb)
    if not samples:
        return (221, 221, 221)
    r = sorted(c[0] for c in samples)[len(samples) // 2]
    g = sorted(c[1] for c in samples)[len(samples) // 2]
    b = sorted(c[2] for c in samples)[len(samples) // 2]
    return (r, g, b)


def _segment_menu_rows(
    image: Image.Image,
    box: tuple[int, int, int, int],
    skip: int = 0,
) -> list[tuple[str, int, int]]:
    """Segment the interior of ``box`` into ``("item"|"sep", y0, y1)`` bands.

    ``skip`` leaves out that many pixels at the left of each row.
    """
    pixels = image.load()
    inner_left = box[0] + 1
    inner_top = box[1] + 1
    inner_right = box[2] - 1
    inner_bottom = box[3] - 1
    if inner_right - inner_left < 8 or inner_bottom - inner_top < 6:
        return []

    bg = _estimate_menu_bg(pixels, inner_left, inner_top, inner_right, inner_bottom)
    margin_start = inner_left + 1
    margin_end = min(inner_right - 1, inner_left + 5)
    body_start = inner_left + 2 + skip
    body_end = inner_right - 2
    body_width = max(1, body_end - body_start)

    scanlines: list[str] = []
    full_width: list[bool] = []
    for y in range(inner_top, inner_bottom):
        right_hits = sum(
            1 for x in range(max(margin_end, inner_right - 5), inner_right - 1)
            if _pixel_diff(pixels[x, y], bg) > 28
        )
        margin_hits = sum(
            1 for x in range(margin_start, margin_end) if _pixel_diff(pixels[x, y], bg) > 28
        )
        margin_frac = margin_hits / max(1, margin_end - margin_start)
        full_width.append(margin_frac >= 0.60 and right_hits >= 3)

        body_hits = 0
        buckets = 8
        bucket_hits = [False] * buckets
        transitions = 0
        prev_ink = False
        cur_ink_run = 0
        max_ink_run = 0
        cur_gap_run = 0
        max_gap_run = 0
        for x in range(body_start, body_end):
            is_ink = _pixel_diff(pixels[x, y], bg) > 28
            if is_ink != prev_ink:
                transitions += 1
                prev_ink = is_ink
            if is_ink:
                body_hits += 1
                b_idx = min(buckets - 1, ((x - body_start) * buckets) // body_width)
                bucket_hits[b_idx] = True
                cur_ink_run += 1
                if cur_ink_run > max_ink_run:
                    max_ink_run = cur_ink_run
                cur_gap_run = 0
            else:
                cur_gap_run += 1
                if cur_gap_run > max_gap_run:
                    max_gap_run = cur_gap_run
                cur_ink_run = 0
        body_frac = body_hits / body_width
        spread = sum(bucket_hits) / buckets

        # Admit only genuine horizontal separators (solid Platinum rule/bevel or uniform
        # 50%-duty dotted rule spanning into the left margin). Rejects wide glyph crossbars
        # in long menu labels that happen to hit >38% of body_width on a scanline.
        is_solid_rule = body_frac >= 0.82 and spread >= 0.875 and transitions <= 6
        is_dotted_rule = (
            body_frac >= 0.40
            and spread >= 0.875
            and margin_frac >= 0.25
            and max_ink_run <= 2
            and max_gap_run <= 3
        )
        if is_solid_rule or is_dotted_rule:
            scanlines.append("sep_cand")
        elif margin_frac >= 0.60 and body_frac >= 0.50:
            scanlines.append("hilite")
        elif body_hits > 0:
            scanlines.append("text")
        else:
            scanlines.append("bg")

    # Convert thin sep_cand runs (<= 4 px) into "sep"; thicker solid runs are "hilite".
    # Ignore thin full-width bevel lines flush against the top or bottom box border
    # (Classic Mac OS 9 Platinum draws a 1px #FFFFFF top bevel at inner_top and a 1px
    # #888888/#999999 bottom bevel at inner_bottom - 1).
    resolved = list(scanlines)
    # White text breaks a highlighted row into rules and text. No label reaches both margins, so
    # a run of full-width lines thicker than a rule is one highlighted row.
    idx = 0
    while idx < len(resolved):
        end = idx
        while end < len(resolved) and full_width[end]:
            end += 1
        if end - idx > 4:
            resolved[idx:end] = ["hilite"] * (end - idx)
        idx = end + 1
    idx = 0
    n_rows = len(resolved)
    while idx < n_rows:
        if resolved[idx] == "sep_cand":
            end = idx + 1
            while end < n_rows and resolved[end] == "sep_cand":
                end += 1
            if (end - idx) <= 4:
                kind = "bg" if (idx == 0 or end == n_rows) else "sep"
            else:
                kind = "hilite"
            for k in range(idx, end):
                resolved[k] = kind
            idx = end
        else:
            idx += 1

    # Bridge 1..2 px internal glyph gaps (e.g., dot on 'i'/'j') within text bands.
    for i in range(1, len(resolved) - 1):
        if resolved[i] == "bg" and resolved[i - 1] == "text":
            if resolved[i + 1] == "text":
                resolved[i] = "text"
            elif i + 2 < len(resolved) and resolved[i + 1] == "bg" and resolved[i + 2] == "text":
                resolved[i] = "text"
                resolved[i + 1] = "text"

    bands: list[tuple[str, int, int]] = []
    i = 0
    while i < len(resolved):
        kind = resolved[i]
        if kind == "bg":
            i += 1
            continue
        end = i + 1
        while end < len(resolved) and resolved[end] == kind:
            end += 1
        y0 = inner_top + i
        y1 = inner_top + end
        if kind == "sep":
            bands.append(("sep", y0, y1))
        elif kind == "hilite":
            if end - i >= 4:
                bands.append(("item", y0, y1))
        elif kind == "text":
            if end - i >= 3:
                bands.append(("item", y0, y1))
        i = end
    return bands


def _match_visual_bands_to_items(
    bands: Sequence[tuple[str, int, int]],
    is_separators: Sequence[bool],
    box: tuple[int, int, int, int],
    target_index: int,
) -> tuple[int, int, int, int] | None:
    """Align detected visual bands with expected item/separator sequence."""
    inner_left = box[0] + 1
    inner_right = box[2] - 1
    if not bands or not is_separators:
        return None

    # Split expected items into sections bounded by separators.
    exp_sections: list[list[int]] = [[]]
    for idx, is_sep in enumerate(is_separators):
        if is_sep:
            exp_sections.append([])
        else:
            exp_sections[-1].append(idx)

    vis_sections: list[list[tuple[int, int]]] = [[]]
    for kind, y0, y1 in bands:
        if kind == "sep":
            vis_sections.append([])
        else:
            vis_sections[-1].append((y0, y1))

    if len(exp_sections) == len(vis_sections):
        for exp_sec, vis_sec in zip(exp_sections, vis_sections):
            if target_index in exp_sec:
                if len(exp_sec) != len(vis_sec):
                    return None
                if any(y1 - y0 >= _MERGED_BAND for y0, y1 in vis_sec):
                    return None
                pos = exp_sec.index(target_index)
                y0, y1 = vis_sec[pos]
                return (inner_left, y0, inner_right, y1)

    # A separator may be drawn so that it does not look like one. Accept a one-to-one count, but
    # not when a visible separator sits where an item should be: that is a different menu.
    if (
        len(bands) == len(is_separators)
        and all(is_sep for (kind, _, _), is_sep in zip(bands, is_separators) if kind == "sep")
        and all(kind == "sep" or y1 - y0 < _MERGED_BAND for kind, y0, y1 in bands)
    ):
        _kind, y0, y1 = bands[target_index]
        return (inner_left, y0, inner_right, y1)
    return None


# Width of the mark and icon columns before a label, measured on live 9.2.2 menus: the Apple menu,
# and Finder's label colors.
_ICON_COLUMNS = (34, 40)
# A text band this tall is several rows joined by their icons. One row, even with a 32 px icon,
# is shorter.
_MERGED_BAND = 33
# Labels of adjacent rows are at most about 12 px apart. A wider gap hides a row.
_ROW_GAP = 16


def _joins_rows(
    bands: Sequence[tuple[str, int, int]], labels: Sequence[tuple[str, int, int]]
) -> bool:
    """Whether one of ``bands`` holds several labels. Two compact rows are no taller than one with
    a large icon, so height alone cannot tell."""
    return any(
        kind != "sep" and sum(k != "sep" and b > top and t < bottom for k, t, b in labels) > 1
        for kind, top, bottom in bands
    )


def _match_label_bands(
    bands: Sequence[tuple[str, int, int]],
    labels: Sequence[tuple[str, int, int]],
    is_separators: Sequence[bool],
    box: tuple[int, int, int, int],
    target_index: int,
) -> tuple[int, int, int, int] | None:
    """Pick from ``labels``, the bands seen when the icon column is left out.

    A name short enough to end inside that column vanishes with it, and a menu that gained a row
    then has the expected count again. So a single row that only ``bands`` shows counts as a row,
    the result must match the whole menu in order, and it must account for all of ``bands``.
    """
    if len(bands) >= len(is_separators):
        return None
    labels = sorted([*labels, *(
        (kind, y0, y1) for kind, y0, y1 in bands
        if kind != "sep" and y1 - y0 < _ROW_GAP
        and not any(k != "sep" and b > y0 and t < y1 for k, t, b in labels)
    )], key=lambda band: band[1])
    if [kind == "sep" for kind, _, _ in labels] != list(is_separators):
        return None
    for kind, top, bottom in bands:
        if kind == "sep":
            continue
        inside = [(y0, y1) for k, y0, y1 in labels if k != "sep" and y1 > top and y0 < bottom]
        if not inside:
            return None
        edges = [top, *(y for span in inside for y in span), bottom]
        if any(edges[i + 1] - edges[i] >= _ROW_GAP for i in range(0, len(edges), 2)):
            return None
    _kind, y0, y1 = labels[target_index]
    return (box[0] + 1, y0, box[2] - 1, y1)


def _locate_row(
    png_path: str | Path,
    guest_size: tuple[int, int] | None,
    separators: Sequence[bool],
    target_index: int,
    *,
    frame_missing: str,
    rows_mismatch: str,
    mode: str,
    expected_left: int | None = None,
    expected_width: int | None = None,
    expected_height: int | None = None,
    bar_height: int = 20,
    anchor: tuple[int, int, int, int] | None = None,
) -> tuple[int, int, int, int]:
    """Find one row of an open menu. ``anchor`` is the submenu's parent item or the popup control.

    ``menu-locator-contract-v1`` holds this and ``driver/menu.rs`` to the same answers.
    """
    if shared_driver.enabled():
        reply = shared_driver.call(
            "locate_menu_row", png=str(png_path), guest=guest_size, mode=mode,
            left=expected_left, bar_height=bar_height, anchor=anchor, width=expected_width,
            height=expected_height, separators=list(separators), target=target_index,
        )
        if "bounds" in reply:
            return tuple(reply["bounds"])
        if reply["refused"] == "frame-not-found":
            raise MenuReviewError(frame_missing)
        if reply["refused"] == "rows-mismatch":
            raise MenuReviewError(f"{rows_mismatch}: {reply['message']}")
        # An unreadable capture says nothing about the guest's menu.
        raise shared_driver.SharedDriverError(reply["message"])

    image = _open_guest_rgb(png_path, guest_size=guest_size)
    popup = mode == "popup"
    box = _find_menu_box(
        image,
        mode=mode,
        expected_left=expected_left,
        expected_width=expected_width,
        expected_height=expected_height,
        bar_height=bar_height,
        anchor_point=((anchor[0] + anchor[2]) // 2, (anchor[1] + anchor[3]) // 2) if popup else None,
        anchor_rect=anchor if popup else None,
        parent_bounds=anchor if mode == "submenu" else None,
    )
    if box is None:
        raise MenuReviewError(frame_missing)
    # Icons sit 2 px apart and join their rows into one band. So also look at the labels alone.
    passes = [
        _segment_menu_rows(image, box, skip=skip)
        for skip in (0, *_ICON_COLUMNS) if box[2] - box[0] >= 2 * skip
    ]
    bands = passes[0]
    bounds = None
    for i, rows in enumerate(passes):
        if bounds is not None:
            break
        if any(_joins_rows(rows, labels) for labels in passes[i + 1:]):
            continue
        bounds = (
            _match_label_bands(bands, rows, separators, box, target_index) if i
            else _match_visual_bands_to_items(rows, separators, box, target_index)
        )
    if bounds is None:
        raise MenuReviewError(
            f"{rows_mismatch}: could not align visual rows ({len(bands)} band(s)) "
            f"with {len(separators)} item(s)"
        )
    return bounds


def locate_menu_item_bounds(
    png_path: str | Path,
    menu: uidump.Menu,
    target_item: uidump.MenuItem,
    *,
    bar_height: int = 20,
    guest_size: tuple[int, int] | None = None,
) -> tuple[int, int, int, int]:
    """Locate ``target_item``'s guest-coordinate bounds inside an open menu screenshot."""
    target_idx = next(
        (i for i, it in enumerate(menu.items) if it is target_item or it.index == target_item.index),
        None,
    )
    if target_idx is None:
        raise MenuSelectionError(f"menu item {target_item.text!r} not in {menu.title!r}")
    return _locate_row(
        png_path,
        guest_size,
        [it.is_separator for it in menu.items],
        target_idx,
        frame_missing=f"open menu frame for {menu.title!r} not found in {png_path}",
        rows_mismatch=f"menu {menu.title!r}",
        mode="menubar",
        expected_left=menu.left,
        expected_width=menu.width,
        expected_height=menu.height,
        bar_height=bar_height,
    )


def locate_submenu_item_bounds(
    png_path: str | Path,
    submenu: uidump.Menu,
    target_item: uidump.MenuItem,
    parent_bounds: tuple[int, int, int, int],
    *,
    guest_size: tuple[int, int] | None = None,
) -> tuple[int, int, int, int]:
    """Locate ``target_item``'s guest-coordinate bounds inside an open cascading submenu."""
    target_idx = next(
        (i for i, it in enumerate(submenu.items) if it is target_item or it.index == target_item.index),
        None,
    )
    if target_idx is None:
        raise MenuSelectionError(f"submenu item {target_item.text!r} not in {submenu.title!r}")
    return _locate_row(
        png_path,
        guest_size,
        [it.is_separator for it in submenu.items],
        target_idx,
        frame_missing=f"open submenu frame for {submenu.title!r} not found near {parent_bounds}",
        rows_mismatch=f"submenu {submenu.title!r}",
        mode="submenu",
        expected_width=submenu.width,
        expected_height=submenu.height,
        anchor=parent_bounds,
    )


def locate_popup_choice_bounds(
    png_path: str | Path,
    popup_item: uidump.Item,
    target_choice: uidump.PopupChoice,
    *,
    guest_size: tuple[int, int] | None = None,
) -> tuple[int, int, int, int]:
    """Locate ``target_choice``'s guest-coordinate bounds inside an open popup menu."""
    popup = popup_item.popup
    if popup is None or not popup.available:
        raise PopupSelectionError("popup inventory unavailable during visual review")
    r = popup_item.rect
    target_idx = next(
        (i for i, c in enumerate(popup.items) if c is target_choice or c.index == target_choice.index),
        None,
    )
    if target_idx is None:
        raise PopupSelectionError(
            f"popup choice {target_choice.label!r} (index={target_choice.index}) missing from inventory"
        )
    return _locate_row(
        png_path,
        guest_size,
        [c.label.strip() == "-" or c.label.startswith("(-") for c in popup.items],
        target_idx,
        frame_missing=f"open popup menu frame for {popup_item.text!r} not found in {png_path}",
        rows_mismatch=f"popup {popup_item.text!r}",
        mode="popup",
        expected_left=(
            max(r.left, r.right - popup.menu_width)
            if popup.menu_width and popup.menu_width > 0
            else r.left
        ),
        expected_width=popup.menu_width,
        expected_height=popup.menu_height,
        anchor=(r.left, r.top, r.right, r.bottom),
    )


# ---------------------------------------------------------------------------
# Public Layer-3 menu, submenu, and popup drivers
# ---------------------------------------------------------------------------


def select_menu(
    driver: Any,
    menu_name: str,
    item_name: str,
    *,
    allow_shortcut: bool = True,
    snapshot: uidump.Snapshot | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    vnc: Any = None,
    settle: float = 1.5,
    review: Callable[..., tuple[int, int, int, int]] | None = None,
    enforce_guards: bool = False,
) -> MenuSelectionResult:
    """Select a named menu item using ``cmdKey`` fast path or closed-loop held drag."""
    active_vnc = _resolve_vnc(driver, vnc)
    snap = snapshot if snapshot is not None else _take_snapshot(
        driver, snapshot_fn, enforce_guards=enforce_guards
    )
    if snap.menu_bar is None:
        raise MenuSelectionError("snapshot has no menu bar")

    menu = _find_menu(snap.menu_bar, menu_name)
    item = _find_menu_item(menu, item_name)
    if not item.enabled:
        raise MenuSelectionError(
            f"menu item {item.text!r} in {menu.title!r} is disabled"
        )
    if item.submenu is not None:
        raise MenuSelectionError(
            f"menu item {item.text!r} in {menu.title!r} opens submenu {item.submenu}; "
            "use select_submenu()"
        )

    raw_shortcut = _valid_shortcut(item) if allow_shortcut else None
    shortcut = (
        raw_shortcut
        if raw_shortcut is not None and _is_unique_shortcut(snap.menu_bar, raw_shortcut)
        else None
    )
    if shortcut is not None:
        combo = _shortcut_combo(shortcut)
        try:
            _send_key(driver, active_vnc, combo)
        except Exception as exc:
            _capture_failure(
                driver,
                f"select_menu:{menu.title}:{item.text}",
                str(exc),
                verdict_class=_verdict_for_exc(exc),
                snapshot=snap,
            )
            raise
        return MenuSelectionResult(
            method="shortcut",
            menu=menu.title,
            item=item.text,
            cmd_key=shortcut,
        )

    _sync_geometry(active_vnc, snap)
    origin_x, origin_y = _menu_title_target(snap.menu_bar, menu)
    bar_height = snap.menu_bar.height if (snap.menu_bar.height and snap.menu_bar.height > 0) else 20
    guest_size = _guest_size_from_snapshot(snap)

    with tempfile.TemporaryDirectory(prefix="sse2e-menu-") as tmp_dir:
        png_path = str(Path(tmp_dir) / "menu-open.png")

        def _review(path: str) -> tuple[int, int, int, int]:
            if review is not None:
                return _call_custom_review(review, path, menu, item)
            return locate_menu_item_bounds(
                path, menu, item, bar_height=bar_height, guest_size=guest_size
            )

        try:
            bounds = _run_vnc_action(
                driver,
                lambda: active_vnc.held_menu_review_select(
                    origin_x, origin_y, png_path, _review, settle=settle
                ),
            )
        except Exception as exc:
            _capture_failure(
                driver,
                f"select_menu:{menu.title}:{item.text}",
                str(exc),
                verdict_class=_verdict_for_exc(exc),
                snapshot=snap,
                screenshot_path=png_path if Path(png_path).is_file() else None,
            )
            raise

    return MenuSelectionResult(
        method="held_menu",
        menu=menu.title,
        item=item.text,
        title_center=(origin_x, origin_y),
        bounds=bounds,
    )


def select_submenu(
    driver: Any,
    menu_name: str,
    parent_item_name: str,
    submenu_item_name: str,
    *,
    allow_shortcut: bool = True,
    snapshot: uidump.Snapshot | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    vnc: Any = None,
    settle: float = 1.0,
    parent_review: Callable[..., tuple[int, int, int, int]] | None = None,
    submenu_review: Callable[..., tuple[int, int, int, int]] | None = None,
    enforce_guards: bool = False,
) -> MenuSelectionResult:
    """Select a hierarchical submenu item via ``MenuBar.submenus`` and horizontal entry."""
    active_vnc = _resolve_vnc(driver, vnc)
    snap = snapshot if snapshot is not None else _take_snapshot(
        driver, snapshot_fn, enforce_guards=enforce_guards
    )
    if snap.menu_bar is None:
        raise MenuSelectionError("snapshot has no menu bar")

    menu = _find_menu(snap.menu_bar, menu_name)
    parent_item = _find_menu_item(menu, parent_item_name)
    if not parent_item.enabled:
        raise MenuSelectionError(
            f"parent menu item {parent_item.text!r} in {menu.title!r} is disabled"
        )
    if parent_item.submenu is None:
        raise MenuSelectionError(
            f"menu item {parent_item.text!r} in {menu.title!r} has no submenu ID"
        )
    submenu = snap.menu_bar.submenu(parent_item.submenu)
    if submenu is None:
        raise MenuSelectionError(
            f"submenu ID {parent_item.submenu} for {parent_item.text!r} missing from MenuBar.submenus"
        )
    if not submenu.enabled:
        raise MenuSelectionError(f"submenu {submenu.title!r} (id={submenu.id}) is disabled")

    sub_item = _find_menu_item(submenu, submenu_item_name)
    if not sub_item.enabled:
        raise MenuSelectionError(
            f"submenu item {sub_item.text!r} in {submenu.title!r} is disabled"
        )

    raw_shortcut = _valid_shortcut(sub_item) if allow_shortcut else None
    shortcut = (
        raw_shortcut
        if raw_shortcut is not None and _is_unique_shortcut(snap.menu_bar, raw_shortcut)
        else None
    )
    if shortcut is not None:
        combo = _shortcut_combo(shortcut)
        try:
            _send_key(driver, active_vnc, combo)
        except Exception as exc:
            _capture_failure(
                driver,
                f"select_submenu:{menu.title}:{parent_item.text}:{sub_item.text}",
                str(exc),
                verdict_class=_verdict_for_exc(exc),
                snapshot=snap,
            )
            raise
        return MenuSelectionResult(
            method="shortcut",
            menu=menu.title,
            item=sub_item.text,
            submenu=submenu.title,
            cmd_key=shortcut,
        )

    _sync_geometry(active_vnc, snap)
    origin_x, origin_y = _menu_title_target(snap.menu_bar, menu)
    bar_height = snap.menu_bar.height if (snap.menu_bar.height and snap.menu_bar.height > 0) else 20
    guest_size = _guest_size_from_snapshot(snap)

    with tempfile.TemporaryDirectory(prefix="sse2e-submenu-") as tmp_dir:
        top_png = str(Path(tmp_dir) / "menu-top.png")
        sub_png = str(Path(tmp_dir) / "menu-sub.png")
        last_png: str | None = None

        try:
            _run_vnc_action(
                driver,
                lambda: active_vnc.open_menu_and_capture(
                    origin_x, top_png, menu_y=origin_y, settle=settle
                ),
            )
            last_png = top_png
            if parent_review is not None:
                parent_bounds = _call_custom_review(parent_review, top_png, menu, parent_item)
            else:
                parent_bounds = locate_menu_item_bounds(
                    top_png, menu, parent_item, bar_height=bar_height, guest_size=guest_size
                )
            parent_x = (parent_bounds[0] + parent_bounds[2]) // 2
            parent_y = (parent_bounds[1] + parent_bounds[3]) // 2

            _run_vnc_action(
                driver,
                lambda: active_vnc.open_submenu_and_capture(
                    origin_x, parent_x, parent_y, sub_png, menu_y=origin_y, settle=settle
                ),
            )
            last_png = sub_png
            if submenu_review is not None:
                sub_bounds = _call_custom_review(submenu_review, sub_png, submenu, sub_item)
            else:
                sub_bounds = locate_submenu_item_bounds(
                    sub_png, submenu, sub_item, parent_bounds, guest_size=guest_size
                )
            sub_x = (sub_bounds[0] + sub_bounds[2]) // 2
            sub_y = (sub_bounds[1] + sub_bounds[3]) // 2

            _run_vnc_action(
                driver,
                lambda: active_vnc.submenu_select(
                    origin_x, parent_x, parent_y, sub_x, sub_y, menu_y=origin_y, settle=settle
                ),
            )
        except Exception as exc:
            _capture_failure(
                driver,
                f"select_submenu:{menu.title}:{parent_item.text}:{sub_item.text}",
                str(exc),
                verdict_class=_verdict_for_exc(exc),
                snapshot=snap,
                screenshot_path=last_png if (last_png and Path(last_png).is_file()) else None,
            )
            raise

    return MenuSelectionResult(
        method="held_submenu",
        menu=menu.title,
        item=sub_item.text,
        submenu=submenu.title,
        title_center=(origin_x, origin_y),
        bounds=sub_bounds,
        parent_bounds=parent_bounds,
    )


def _find_popup_item(
    snap: uidump.Snapshot,
    *,
    item: uidump.Item | None = None,
    window: uidump.Window | None = None,
    window_title: str | None = None,
    menu_id: int | None = None,
    **item_criteria: Any,
) -> tuple[uidump.Window, uidump.Item]:
    if window is not None:
        win = window
    elif window_title is not None:
        win = uidump.assert_window(snap, title=window_title)
    else:
        win = snap.front_window()
        if win is None:
            raise PopupSelectionError("no front window in snapshot for popup selection")

    if not snap.clickable(win):
        raise PopupSelectionError(f"window {win.title!r} is not clickable right now")

    if item is not None:
        for candidate in win.items:
            if candidate.index == item.index and (
                candidate.popup is not None or item.popup is not None
            ):
                return win, candidate
        return win, item

    candidates = []
    for it in win.items:
        if it.popup is None:
            continue
        if menu_id is not None and it.popup.menu_id != menu_id:
            continue
        if "text" in item_criteria and it.text != item_criteria["text"]:
            continue
        if "text_contains" in item_criteria and item_criteria["text_contains"] not in it.text:
            continue
        if "index" in item_criteria and it.index != item_criteria["index"]:
            continue
        if it.hidden is True or it.actionable is False:
            continue
        candidates.append(it)

    if len(candidates) == 1:
        return win, candidates[0]
    if len(candidates) > 1:
        raise PopupSelectionError(
            f"multiple popup controls matched in {win.title!r}: "
            f"{[(c.index, c.text) for c in candidates]}"
        )
    raise PopupSelectionError(
        f"no actionable popup control matched in {win.title!r}; "
        f"popups={[(i.index, i.text, i.popup.menu_id) for i in win.items if i.popup is not None]}"
    )


def _resolve_popup_choice(
    popup: uidump.PopupInventory,
    choice: str | int,
) -> uidump.PopupChoice:
    if isinstance(choice, int) and not isinstance(choice, bool):
        for entry in popup.items:
            if entry.index == choice:
                return entry
        raise PopupSelectionError(
            f"popup choice index {choice} not found in menuID={popup.menu_id}; "
            f"indices={[c.index for c in popup.items]}"
        )
    if isinstance(choice, str):
        exact = [c for c in popup.items if c.label == choice]
        if len(exact) == 1:
            return exact[0]
        if len(exact) > 1:
            raise PopupSelectionError(f"popup choice {choice!r} is ambiguous")
        stripped = choice.strip()
        norm = [c for c in popup.items if c.label.strip() == stripped]
        if len(norm) == 1:
            return norm[0]
        if len(norm) > 1:
            raise PopupSelectionError(f"popup choice {choice!r} is ambiguous")
        raise PopupSelectionError(
            f"popup choice {choice!r} not found; labels={[c.label for c in popup.items]}"
        )
    raise TypeError(f"popup choice must be str or int, got {type(choice).__name__}")


def select_popup(
    driver: Any,
    choice: str | int,
    *,
    item: uidump.Item | None = None,
    window: uidump.Window | None = None,
    window_title: str | None = None,
    menu_id: int | None = None,
    snapshot: uidump.Snapshot | None = None,
    snapshot_fn: Callable[..., uidump.Snapshot] | None = None,
    vnc: Any = None,
    settle: float = 1.5,
    max_attempts: int = 4,
    readback_timeout: float = 8.0,
    readback_poll: float = 0.25,
    review: Callable[..., tuple[int, int, int, int]] | None = None,
    verify_fn: Callable[[uidump.Snapshot, uidump.Item], bool] | None = None,
    guards_pipeline: guards.GuardPipeline
    | Callable[[guards.GuardContext], Sequence[guards.GuardFinding]]
    | None = None,
    enforce_guards: bool = False,
    **item_criteria: Any,
) -> PopupSelectionResult:
    """Drive a classic Popup Menu CDEF closed-loop via ``Item.rect`` and ``PopupInventory``.

    Never uses blind Y-index math: opens the popup with ``Vnc.held_menu_review_select()``,
    locates the target choice's pixel row visually inside the open popup frame, drags and
    releases, then verifies via live ``Snapshot`` readback that ``selected_index`` and
    ``selected_label`` converged to the requested choice.
    """
    if max_attempts < 1:
        raise ValueError("max_attempts must be >= 1")

    active_vnc = _resolve_vnc(driver, vnc)
    snap = snapshot if snapshot is not None else _take_snapshot(
        driver, snapshot_fn, enforce_guards=enforce_guards
    )
    _win, popup_item = _find_popup_item(
        snap,
        item=item,
        window=window,
        window_title=window_title,
        menu_id=menu_id,
        **item_criteria,
    )
    if not popup_item.enabled:
        raise PopupSelectionError(f"popup control {popup_item.text!r} is disabled")
    if popup_item.hidden is True:
        raise PopupSelectionError(f"popup control {popup_item.text!r} is hidden")
    if popup_item.actionable is False:
        reason = popup_item.live_reason or popup_item.live_state or "not actionable"
        raise PopupSelectionError(f"popup control {popup_item.text!r} is not actionable ({reason})")

    popup = popup_item.popup
    if popup is None or not popup.available:
        reason = popup.reason if popup is not None else "missing popup metadata"
        raise PopupSelectionError(
            f"popup control {popup_item.text!r} inventory unavailable: {reason}"
        )

    target = _resolve_popup_choice(popup, choice)
    if not target.enabled:
        raise PopupSelectionError(f"popup choice {target.label!r} (index={target.index}) is disabled")

    if popup.selected_index == target.index and popup.selected_label == target.label:
        if verify_fn is None or verify_fn(snap, popup_item):
            return PopupSelectionResult(
                menu_id=popup.menu_id,
                selected_index=target.index,
                selected_label=target.label,
                attempts=0,
                already_selected=True,
            )

    last_bounds: tuple[int, int, int, int] | None = None
    last_png: str | None = None
    last_snap = snap
    current_item = popup_item
    effective_guards: Any = (
        guards_pipeline if guards_pipeline is not None else (
            getattr(driver, "guard_pipeline", None) if enforce_guards else None
        )
    )
    readback_fn = _resolve_snapshot_fn(driver, snapshot_fn)

    def _readback_for_wait(*, timeout: float = 5.0) -> uidump.Snapshot:
        try:
            sig = inspect.signature(readback_fn)
            kwargs: dict[str, Any] = {}
            if "timeout" in sig.parameters:
                kwargs["timeout"] = timeout
            if "enforce_guards" in sig.parameters:
                kwargs["enforce_guards"] = False
            return readback_fn(**kwargs)
        except (TypeError, ValueError):
            return readback_fn()

    with tempfile.TemporaryDirectory(prefix="sse2e-popup-") as tmp_dir:
        for attempt in range(1, max_attempts + 1):
            _sync_geometry(active_vnc, last_snap)
            cx, cy = current_item.rect.center
            guest_size = _guest_size_from_snapshot(last_snap)
            png_path = str(Path(tmp_dir) / f"popup-open-{attempt}.png")
            last_png = png_path

            def _review(path: str) -> tuple[int, int, int, int]:
                if review is not None:
                    return _call_custom_review(review, path, current_item.popup, target)
                return locate_popup_choice_bounds(
                    path, current_item, target, guest_size=guest_size
                )

            try:
                last_bounds = _run_vnc_action(
                    driver,
                    lambda: active_vnc.held_menu_review_select(
                        cx, cy, png_path, _review, settle=settle
                    ),
                )
            except Exception as exc:
                _capture_failure(
                    driver,
                    f"select_popup:{target.label}",
                    str(exc),
                    verdict_class=_verdict_for_exc(exc),
                    snapshot=last_snap,
                    screenshot_path=png_path if Path(png_path).is_file() else None,
                )
                raise

            landed_item: uidump.Item | None = None
            prior_selected = current_item.popup.selected_index if current_item.popup else None

            def _popup_converged_or_moved(s: uidump.Snapshot) -> bool:
                nonlocal landed_item
                lookup_kwargs: dict[str, Any] = {
                    "window_title": window_title,
                    "menu_id": popup.menu_id if menu_id is None else menu_id,
                }
                if menu_id is None and popup.menu_id is None:
                    lookup_kwargs["index"] = current_item.index
                try:
                    _w, candidate = _find_popup_item(s, **lookup_kwargs)
                except PopupSelectionError:
                    return False
                if candidate.popup is None or not candidate.popup.available:
                    return False
                landed_item = candidate
                if (
                    candidate.popup.selected_index == target.index
                    and candidate.popup.selected_label == target.label
                ):
                    return verify_fn is None or verify_fn(s, candidate)
                return candidate.popup.selected_index != prior_selected

            try:
                last_snap = waits.wait_for_snapshot(
                    _readback_for_wait,
                    _popup_converged_or_moved,
                    step=f"popup_readback:{target.label}:attempt_{attempt}",
                    timeout=readback_timeout,
                    poll=readback_poll,
                    guards_pipeline=effective_guards,
                    session=getattr(driver, "session", None),
                    alive=getattr(driver, "alive", None),
                    log_fn=getattr(driver, "_log_fn", None),
                    artifacts_dir=getattr(driver, "artifacts_dir", None),
                    capture_bundle_on_failure=False,
                    clock=getattr(driver, "_clock", waits.time.monotonic),
                    sleep=getattr(driver, "_sleep", waits.time.sleep),
                )
            except session_mod.LifecycleLeaseError as exc:
                _capture_failure(
                    driver,
                    f"select_popup:{target.label}",
                    str(exc),
                    verdict_class="UNMEASURED",
                    snapshot=last_snap,
                    screenshot_path=png_path if Path(png_path).is_file() else None,
                )
                raise
            except waits.WaitTimeoutError:
                # Re-read one final snapshot to see if selection stayed unchanged.
                lookup_kwargs = {
                    "window_title": window_title,
                    "menu_id": popup.menu_id if menu_id is None else menu_id,
                }
                if menu_id is None and popup.menu_id is None:
                    lookup_kwargs["index"] = current_item.index
                try:
                    last_snap = _readback_for_wait(timeout=min(2.0, readback_timeout))
                    _, current_item = _find_popup_item(last_snap, **lookup_kwargs)
                except Exception:
                    pass
                continue

            if landed_item is not None:
                current_item = landed_item
                cur_popup = current_item.popup
                if (
                    cur_popup is not None
                    and cur_popup.available
                    and cur_popup.selected_index == target.index
                    and cur_popup.selected_label == target.label
                    and (verify_fn is None or verify_fn(last_snap, current_item))
                ):
                    return PopupSelectionResult(
                        menu_id=cur_popup.menu_id,
                        selected_index=target.index,
                        selected_label=target.label,
                        attempts=attempt,
                        already_selected=False,
                        bounds=last_bounds,
                        converged=True,
                    )

    cur = current_item.popup
    got_idx = cur.selected_index if cur is not None else None
    got_lbl = cur.selected_label if cur is not None else None
    reason = (
        f"popup {popup_item.text!r} did not converge to {target.label!r} (index={target.index}) "
        f"after {max_attempts} attempt(s); last={got_lbl!r} (index={got_idx})"
    )
    _capture_failure(
        driver,
        f"select_popup:{target.label}",
        reason,
        snapshot=last_snap,
        screenshot_path=last_png if (last_png and Path(last_png).is_file()) else None,
    )
    raise PopupSelectionError(reason)


def menus_ready(
    snap: uidump.Snapshot,
    *,
    menu_title: str,
    item_text: str | None = None,
    require_menus: Sequence[str] = (),
    forbidden_menus: Sequence[str] = (),
) -> bool:
    """Return True iff ``snap`` is non-modal and its live menu bar exposes ``menu_title``."""
    if snap.front_dialog() is not None or snap.modal_active:
        return False
    mb = snap.menu_bar
    if mb is None or not mb.menus:
        return False
    for forbidden in forbidden_menus:
        if mb.menu(forbidden) is not None:
            return False
    for required in require_menus:
        req_menu = mb.menu(required)
        if req_menu is None or not req_menu.enabled:
            return False
    menu = mb.menu(menu_title)
    if menu is None or not menu.enabled:
        return False
    if item_text is not None:
        item = menu.item(item_text)
        if item is None or not item.enabled:
            return False
    return True


def wait_for_menu_ready(
    driver: Any,
    *,
    menu_title: str,
    item_text: str | None = None,
    require_menus: Sequence[str] = (),
    forbidden_menus: Sequence[str] = (),
    timeout: float = 15.0,
    poll: float = 0.25,
    step: str | None = None,
) -> uidump.Snapshot:
    """Wait until ``menus_ready(...)`` holds on a fresh non-modal UI snapshot."""
    label = step or f"wait_for_menu_ready:{menu_title}:{item_text or '*'}"

    def _pred(snap: uidump.Snapshot) -> uidump.Snapshot | None:
        return (
            snap
            if menus_ready(
                snap,
                menu_title=menu_title,
                item_text=item_text,
                require_menus=require_menus,
                forbidden_menus=forbidden_menus,
            )
            else None
        )

    if hasattr(driver, "wait_for") and callable(driver.wait_for):
        return driver.wait_for(_pred, step=label, timeout=timeout, poll=poll)

    snap_fn = _resolve_snapshot_fn(driver)
    return waits.wait_for_snapshot(
        snap_fn,
        _pred,
        step=label,
        timeout=timeout,
        poll=poll,
        guards_pipeline=getattr(driver, "guard_pipeline", None),
        session=getattr(driver, "session", None),
        vnc=_resolve_vnc(driver),
        alive=getattr(driver, "alive", None),
        log_fn=getattr(driver, "_log_fn", None),
        artifacts_dir=getattr(driver, "artifacts_dir", None),
        clock=getattr(driver, "_clock", waits.time.monotonic),
        sleep=getattr(driver, "_sleep", waits.time.sleep),
    )
