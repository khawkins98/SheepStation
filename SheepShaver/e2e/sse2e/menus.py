"""Layer-3 semantic menu, submenu, and closed-loop popup CDEF drivers.

Strictly obeys ``ARCHITECTURE.md`` §1, §5 and ``MENUBAR-READ-SPEC.md``:
  - Imports only Layer 1/2 modules (``failure_bundle``, ``guards``,
    ``shared_driver``, ``uidump``, ``vnc``, ``waits``) plus stdlib. Never imports ``driver``,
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
    unmeasured = (session_mod.LifecycleLeaseError, shared_driver.SharedDriverError)
    return "UNMEASURED" if isinstance(exc, unmeasured) else "FAIL"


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
    """Return True iff ``shortcut`` matches at most one item in ``menu_bar``.

    Bare ``Cmd-<key>`` dispatches case-insensitively across the live ``MenuBar``
    and collides when two items share the same letter. An item marked disabled
    counts too: many applications correct the marks when the key arrives, so
    Save As... could run a Save that looked disabled. Does not model
    modifier-qualified shortcuts (Option/Shift) or unlisted dynamic items.
    """
    target = shortcut.lower()
    hits = 0
    for candidate_menu in (*menu_bar.menus, *menu_bar.submenus):
        if not candidate_menu.enabled:
            continue
        for candidate in candidate_menu.items:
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

    ``SheepStation/core/src/driver/menu.rs`` decides, here and in the MCP server.
    """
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

    shared_driver.require()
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

    shared_driver.require()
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

    shared_driver.require()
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
