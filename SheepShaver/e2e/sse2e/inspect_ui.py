"""Lightweight read-only developer UI inspection CLI (live + offline).

Attaches read-only to a running emulator via:
  - ``--rpc <socket>`` (C2.0 ``RPC_METHOD_UI_SNAPSHOT``, ``id=17``)
  - ``--dump-dir <dir>`` (``NS_UI_DUMP_DIR`` file-poll handshake)
  - ``--slot <slot_dir>`` (resolves ``lease`` -> ``rundir`` -> RPC/dump-dir)
or reads offline artifacts via ``--snapshot-json <path>`` and ``--screenshot <path>``.

Prints ``uidump.Snapshot.render()`` plus a ``MenuBar`` / ``submenus`` summary,
and optionally writes an annotated PNG overlay (``--out <path.png>``) showing
color-coded windows, control states (actionable/disabled/hidden), and live
``MenuBar`` title bounds. No input injection. Explicit foreground and
selection queries run guest code and may affect the state being observed.
"""
from __future__ import annotations

import argparse
import json
import secrets
import shlex
import time
import sys
import tempfile
from contextlib import ExitStack
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Callable, Sequence

from PIL import Image, ImageDraw, ImageFont

from . import newworld, process_census, rpc, session, uidump
from .vnc import Vnc, map_display_axis


# Distinct high-contrast RGB palette for the annotated PNG overlay.
COLOR_WINDOW = (37, 99, 235)         # blue: normal window
COLOR_DIALOG = (6, 182, 212)         # cyan: dialog / dialogKind window
COLOR_WINDOW_INACTIVE = (120, 120, 130)  # muted gray: hidden/collapsed window
COLOR_ITEM_ACTIONABLE = (22, 163, 74)    # green: actionable control
COLOR_ITEM_DISABLED = (220, 38, 38)      # red: disabled/dimmed control
COLOR_ITEM_HIDDEN = (245, 158, 11)       # orange: hidden control (+16384 / !vis)
COLOR_ITEM_OTHER = (156, 163, 175)       # slate: staticText / unknown state
COLOR_MENUBAR = (147, 51, 234)           # purple: live MenuBar title bounds


class InspectError(RuntimeError):
    """Raised when inspection inputs cannot be resolved or read."""


@dataclass(frozen=True)
class MenuTitleBound:
    """Resolved horizontal menu title span ``[left, right)`` on the menu bar."""

    menu_id: int | None
    title: str
    left: int | None
    right: int | None
    enabled: bool
    role: str | None = None
    width: int | None = None
    height: int | None = None
    item_count: int = 0


@dataclass(frozen=True)
class OverlaySummary:
    """Structured counts and labels produced while rendering an overlay PNG."""

    windows_drawn: int
    items_actionable: int
    items_disabled: int
    items_hidden: int
    items_other: int
    menus_drawn: int
    submenus_count: int
    menu_bounds: tuple[MenuTitleBound, ...]
    window_labels: tuple[str, ...]
    item_labels: tuple[str, ...]


def _ascii_safe_label(text: str) -> str:
    """Replace Apple U+F8FF with 'Apple' and strip ASCII control characters."""
    cleaned = text.replace("\uf8ff", "Apple")
    return "".join(ch for ch in cleaned if ord(ch) >= 0x20 and ord(ch) != 0x7F)


def _extract_menu_bar_dict(snap: uidump.Snapshot) -> dict[str, Any] | None:
    raw = snap.raw if isinstance(getattr(snap, "raw", None), dict) else {}
    raw_mb = raw.get("menuBar")
    if isinstance(raw_mb, dict):
        return raw_mb
    if snap.menu_bar is not None:
        return {
            "height": getattr(snap.menu_bar, "height", None),
            "lastRight": getattr(
                snap.menu_bar, "last_right", getattr(snap.menu_bar, "lastRight", None)
            ),
            "menus": [
                {
                    "id": getattr(m, "id", None),
                    "title": getattr(m, "title", ""),
                    "menuLeft": getattr(m, "left", None),
                    "menuTitleRight": getattr(
                        m,
                        "title_right",
                        getattr(m, "menu_title_right", getattr(m, "menuTitleRight", None)),
                    ),
                    "menuWidth": getattr(m, "width", None),
                    "menuHeight": getattr(m, "height", None),
                    "enabled": getattr(m, "enabled", True),
                    "role": getattr(m, "role", None),
                    "items": [
                        {
                            "index": getattr(it, "index", 0),
                            "text": getattr(it, "text", ""),
                            "enabled": getattr(it, "enabled", True),
                            "cmdKey": getattr(it, "cmd_key", None),
                            "submenu": getattr(it, "submenu", None),
                        }
                        for it in getattr(m, "items", [])
                    ],
                }
                for m in getattr(snap.menu_bar, "menus", [])
            ],
            "submenus": getattr(snap.menu_bar, "submenus", []),
        }
    return None


def resolve_menu_title_bounds(snap: uidump.Snapshot) -> tuple[int | None, int | None, list[MenuTitleBound]]:
    """Return ``(bar_height, last_right, bounds)`` from ``snap.raw['menuBar']`` or ``snap.menu_bar``."""
    mb = _extract_menu_bar_dict(snap)
    if mb is None:
        return None, None, []

    bar_height = mb.get("height")
    if bar_height is None and snap.menu_bar is not None:
        bar_height = getattr(snap.menu_bar, "height", None)

    last_right = mb.get("lastRight")
    if last_right is None and snap.menu_bar is not None:
        last_right = getattr(
            snap.menu_bar, "last_right", getattr(snap.menu_bar, "lastRight", None)
        )

    raw_menus = mb.get("menus")
    if not isinstance(raw_menus, list):
        raw_menus = []

    obj_menus = list(getattr(snap.menu_bar, "menus", []) or []) if snap.menu_bar is not None else []
    count = max(len(raw_menus), len(obj_menus))
    bounds: list[MenuTitleBound] = []

    def _left_at(idx: int) -> int | None:
        if idx < len(raw_menus) and isinstance(raw_menus[idx], dict):
            val = raw_menus[idx].get("menuLeft")
            if isinstance(val, int) and not isinstance(val, bool):
                return val
        if idx < len(obj_menus):
            val = getattr(obj_menus[idx], "left", None)
            if isinstance(val, int) and not isinstance(val, bool):
                return val
        return None

    for idx in range(count):
        rm = raw_menus[idx] if idx < len(raw_menus) and isinstance(raw_menus[idx], dict) else {}
        om = obj_menus[idx] if idx < len(obj_menus) else None

        menu_id = rm.get("id", getattr(om, "id", None) if om is not None else None)
        title = rm.get("title", getattr(om, "title", "") if om is not None else "")
        enabled = bool(rm.get("enabled", getattr(om, "enabled", True) if om is not None else True))
        role = rm.get("role", getattr(om, "role", None) if om is not None else None)
        width = rm.get("menuWidth", getattr(om, "width", None) if om is not None else None)
        height = rm.get("menuHeight", getattr(om, "height", None) if om is not None else None)
        raw_items = rm.get("items")
        item_count = len(raw_items) if isinstance(raw_items, list) else (
            len(getattr(om, "items", []) or []) if om is not None else 0
        )

        left = _left_at(idx)
        right = rm.get("menuTitleRight")
        if right is None and om is not None:
            right = getattr(
                om,
                "title_right",
                getattr(om, "menu_title_right", getattr(om, "menuTitleRight", None)),
            )
        if not (isinstance(right, int) and not isinstance(right, bool)) or (
            left is not None and right <= left
        ):
            right = None
        if right is None and left is not None:
            if idx + 1 < count:
                next_left = _left_at(idx + 1)
                if next_left is not None and next_left > left:
                    right = next_left
            elif isinstance(last_right, int) and not isinstance(last_right, bool) and last_right > left:
                right = last_right
            elif (
                idx + 1 == count
                and isinstance(last_right, int)
                and not isinstance(last_right, bool)
                and left >= last_right
            ):
                # Classic OS 9 right-aligns the Application menu past lastRight; raw dumps can
                # report menuTitleRight==lastRight (< left). Bound by screen.width when known.
                raw = snap.raw if isinstance(getattr(snap, "raw", None), dict) else {}
                screen = raw.get("screen")
                screen_w = screen.get("width") if isinstance(screen, dict) else None
                if isinstance(screen_w, int) and not isinstance(screen_w, bool) and screen_w > left:
                    right = screen_w

        bounds.append(
            MenuTitleBound(
                menu_id=menu_id,
                title=str(title),
                left=left,
                right=right,
                enabled=enabled,
                role=role,
                width=width,
                height=height,
                item_count=item_count,
            )
        )

    return bar_height, last_right, bounds


def _window_dialog_kind(win: uidump.Window) -> Any:
    raw_d = getattr(win, "_d", {}) or {}
    if "dialogKind" in raw_d and raw_d["dialogKind"] is not None:
        return raw_d["dialogKind"]
    if win.is_dialog:
        return raw_d.get("modality") or "dialog"
    return "none"


def window_label(win: uidump.Window, snap: uidump.Snapshot) -> str:
    dk = _window_dialog_kind(win)
    front = " FRONT" if win.index == snap.front_index else ""
    title = _ascii_safe_label(win.title)
    return f"[{win.index}] {title!r} class={win.window_class or '?'} dialogKind={dk}{front}"


def classify_item_state(item: uidump.Item) -> str:
    """Classify an item into ``hidden``, ``disabled``, ``actionable``, or ``other``."""
    if item.hidden is True:
        return "hidden"
    if not item.enabled or item.dimmed:
        return "disabled"
    if item.actionable is True:
        return "actionable"
    return "other"


def item_label(item: uidump.Item) -> str:
    state = classify_item_state(item)
    if state == "other" and item.actionable is False:
        state_tag = "non-actionable"
    else:
        state_tag = state
    text = _ascii_safe_label(item.text)
    return f"[{item.index}] {item.type or 'item'} {text!r} ({state_tag})"


def _availability(entry: dict) -> str:
    enabled = entry.get("enabled")
    return " (enabled)" if enabled is True else " (disabled)" if enabled is False else " (unknown)"


def format_menu_bar_summary(snap: uidump.Snapshot) -> str:
    """Format raw ``menuBar`` / ``submenus`` details when present in ``snap``."""
    mb = _extract_menu_bar_dict(snap)
    if mb is None:
        return ""
    bar_height, last_right, bounds = resolve_menu_title_bounds(snap)
    raw_menus = mb.get("menus") if isinstance(mb.get("menus"), list) else []
    raw_submenus = mb.get("submenus") if isinstance(mb.get("submenus"), list) else []

    lr_text = str(last_right) if last_right is not None else "?"
    h_text = str(bar_height) if bar_height is not None else "?"
    lines = [
        f"MenuBar height={h_text} lastRight={lr_text} menus={len(bounds)} submenus={len(raw_submenus)}"
    ]
    for idx, bound in enumerate(bounds):
        left_s = str(bound.left) if bound.left is not None else "?"
        right_s = str(bound.right) if bound.right is not None else "?"
        w_s = str(bound.width) if bound.width is not None else "?"
        h_s = str(bound.height) if bound.height is not None else "?"
        dis = _availability(raw_menus[idx] if idx < len(raw_menus) else {})
        role_s = f" role={bound.role}" if bound.role else ""
        lines.append(
            f"  Menu[{bound.menu_id}] {_ascii_safe_label(bound.title)!r} "
            f"x=({left_s}..{right_s}) size={w_s}x{h_s} items={bound.item_count}{role_s}{dis}"
        )
        raw_m = raw_menus[idx] if idx < len(raw_menus) and isinstance(raw_menus[idx], dict) else {}
        for it in raw_m.get("items", []) or []:
            if not isinstance(it, dict):
                continue
            cmd = f" Cmd-{it['cmdKey']}" if it.get("cmdKey") else ""
            sub = f" -> submenu={it['submenu']}" if it.get("submenu") is not None else ""
            it_dis = _availability(it)
            lines.append(
                f"      - [{it.get('index', '?')}] {_ascii_safe_label(str(it.get('text', '')))!r}{cmd}{sub}{it_dis}"
            )

    if raw_submenus:
        lines.append(f"Submenus ({len(raw_submenus)}):")
        for sm in raw_submenus:
            if not isinstance(sm, dict):
                continue
            dis = _availability(sm)
            items = sm.get("items") if isinstance(sm.get("items"), list) else []
            lines.append(
                f"  Submenu[{sm.get('id', '?')}] {_ascii_safe_label(str(sm.get('title', '')))!r} "
                f"size={sm.get('menuWidth', '?')}x{sm.get('menuHeight', '?')} "
                f"items={len(items)}{dis}"
            )
            for it in items:
                if not isinstance(it, dict):
                    continue
                cmd = f" Cmd-{it['cmdKey']}" if it.get("cmdKey") else ""
                sub = f" -> submenu={it['submenu']}" if it.get("submenu") is not None else ""
                it_dis = _availability(it)
                lines.append(
                    f"      - [{it.get('index', '?')}] {_ascii_safe_label(str(it.get('text', '')))!r}{cmd}{sub}{it_dis}"
                )
    return "\n".join(lines)


def render_inspection(snap: uidump.Snapshot) -> str:
    """Render ``uidump.Snapshot.render()`` plus window ``dialogKind`` and ``MenuBar`` summaries."""
    sections = [snap.render()]
    win_details = [
        f"  {window_label(w, snap)}"
        for w in snap.windows
        if "dialogKind" in (getattr(w, "_d", {}) or {}) or w.is_dialog
    ]
    if win_details:
        sections.append("Window details:\n" + "\n".join(win_details))
    menu_summary = format_menu_bar_summary(snap)
    if menu_summary:
        sections.append(menu_summary)
    return "\n\n".join(sections)


def _scale_box(
    left: int,
    top: int,
    right: int,
    bottom: int,
    guest_size: tuple[int, int] | None,
    img_size: tuple[int, int],
) -> tuple[int, int, int, int] | None:
    iw, ih = img_size
    if guest_size is not None and guest_size != img_size:
        gw, gh = guest_size
        if gw > 1 and gh > 1 and iw > 1 and ih > 1:
            left = map_display_axis(max(0, min(left, gw - 1)), gw, iw)
            right = map_display_axis(max(0, min(right, gw - 1)), gw, iw)
            top = map_display_axis(max(0, min(top, gh - 1)), gh, ih)
            bottom = map_display_axis(max(0, min(bottom, gh - 1)), gh, ih)
    x0 = max(0, min(iw - 1, left))
    y0 = max(0, min(ih - 1, top))
    x1 = max(0, min(iw - 1, right))
    y1 = max(0, min(ih - 1, bottom))
    if x1 <= x0 or y1 <= y0:
        return None
    return (x0, y0, x1, y1)


def _draw_tag(
    draw: ImageDraw.ImageDraw,
    font: ImageFont.ImageFont,
    x: int,
    y: int,
    text: str,
    color: tuple[int, int, int],
    img_size: tuple[int, int],
) -> None:
    bbox = draw.textbbox((0, 0), text, font=font)
    tw = max(1, bbox[2] - bbox[0])
    th = max(1, bbox[3] - bbox[1])
    iw, ih = img_size
    tx = max(0, min(iw - tw - 4, x))
    ty = max(0, min(ih - th - 4, y))
    draw.rectangle((tx, ty, tx + tw + 4, ty + th + 3), fill=(18, 18, 24, 215), outline=(*color, 255))
    draw.text((tx + 2, ty + 1), text, font=font, fill=(255, 255, 255, 255))


def annotate_screenshot(
    source: Image.Image | Path | str,
    snap: uidump.Snapshot,
    out_path: Path | str | None = None,
) -> tuple[Image.Image, OverlaySummary]:
    """Draw color-coded windows, controls, and live MenuBar bounds onto ``source``."""
    if isinstance(source, Image.Image):
        base = source.convert("RGBA")
    else:
        with Image.open(source) as opened:
            base = opened.convert("RGBA")

    overlay = Image.new("RGBA", base.size, (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    font = ImageFont.load_default()
    iw, ih = base.size

    raw_screen = snap.raw.get("screen") if isinstance(getattr(snap, "raw", None), dict) else None
    guest_size: tuple[int, int] | None = None
    if isinstance(raw_screen, dict):
        sw, sh = raw_screen.get("width"), raw_screen.get("height")
        if isinstance(sw, int) and isinstance(sh, int) and sw > 0 and sh > 0:
            guest_size = (sw, sh)

    windows_drawn = 0
    window_labels: list[str] = []
    for win in snap.windows:
        cb = win.content_bounds
        scaled = _scale_box(cb.left, cb.top, cb.right, cb.bottom, guest_size, base.size)
        if scaled is None:
            continue
        if not win.visible or win.collapsed:
            color = COLOR_WINDOW_INACTIVE
        elif win.is_dialog or (getattr(win, "_d", {}) or {}).get("dialogKind"):
            color = COLOR_DIALOG
        else:
            color = COLOR_WINDOW
        draw.rectangle(scaled, outline=(*color, 245), width=2)
        lbl = window_label(win, snap)
        window_labels.append(lbl)
        _draw_tag(draw, font, scaled[0], max(0, scaled[1] - 14), lbl, color, base.size)
        windows_drawn += 1

    counts = {"actionable": 0, "disabled": 0, "hidden": 0, "other": 0}
    color_by_state = {
        "actionable": COLOR_ITEM_ACTIONABLE,
        "disabled": COLOR_ITEM_DISABLED,
        "hidden": COLOR_ITEM_HIDDEN,
        "other": COLOR_ITEM_OTHER,
    }
    item_labels: list[str] = []
    for win in snap.windows:
        for item in win.items:
            state = classify_item_state(item)
            counts[state] += 1
            r = item.rect
            scaled = _scale_box(r.left, r.top, r.right, r.bottom, guest_size, base.size)
            if scaled is None:
                continue
            color = color_by_state[state]
            draw.rectangle(scaled, outline=(*color, 245), fill=(*color, 36), width=2)
            lbl = item_label(item)
            item_labels.append(lbl)
            _draw_tag(draw, font, scaled[0], scaled[1], lbl, color, base.size)

    bar_height, last_right, menu_bounds = resolve_menu_title_bounds(snap)
    menus_drawn = 0
    mb_dict = _extract_menu_bar_dict(snap)
    submenus_count = (
        len(mb_dict.get("submenus", []))
        if isinstance(mb_dict, dict) and isinstance(mb_dict.get("submenus"), list)
        else 0
    )
    bar_h = bar_height if isinstance(bar_height, int) and bar_height > 0 else 20
    if isinstance(last_right, int) and last_right > 0:
        bar_box = _scale_box(0, 0, last_right, bar_h, guest_size, base.size)
        if bar_box is not None:
            draw.rectangle(bar_box, outline=(*COLOR_MENUBAR, 180), width=1)
    for bound in menu_bounds:
        if bound.left is None:
            continue
        if bound.right is not None and bound.right > bound.left:
            mbox = _scale_box(bound.left, 0, bound.right, bar_h, guest_size, base.size)
            if mbox is not None:
                draw.rectangle(mbox, outline=(*COLOR_MENUBAR, 255), fill=(*COLOR_MENUBAR, 48), width=2)
                _draw_tag(
                    draw,
                    font,
                    mbox[0],
                    min(ih - 14, mbox[3] + 2),
                    _ascii_safe_label(bound.title),
                    COLOR_MENUBAR,
                    base.size,
                )
                menus_drawn += 1
        else:
            pt = _scale_box(bound.left, 0, bound.left + 2, bar_h, guest_size, base.size)
            if pt is not None:
                draw.line((pt[0], pt[1], pt[0], pt[3]), fill=(*COLOR_MENUBAR, 255), width=2)
                menus_drawn += 1

    annotated = Image.alpha_composite(base, overlay).convert("RGB")
    if out_path is not None:
        dest = Path(out_path)
        dest.parent.mkdir(parents=True, exist_ok=True)
        annotated.save(dest, format="PNG")

    summary = OverlaySummary(
        windows_drawn=windows_drawn,
        items_actionable=counts["actionable"],
        items_disabled=counts["disabled"],
        items_hidden=counts["hidden"],
        items_other=counts["other"],
        menus_drawn=menus_drawn,
        submenus_count=submenus_count,
        menu_bounds=tuple(menu_bounds),
        window_labels=tuple(window_labels),
        item_labels=tuple(item_labels),
    )
    return annotated, summary


def _parse_env_tokens(env_line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    try:
        tokens = shlex.split(env_line)
    except ValueError:
        tokens = env_line.split()
    for tok in tokens:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def resolve_slot_endpoints(slot_or_rundir: Path) -> dict[str, Any]:
    """Resolve read-only RPC socket and dump_dir from a slot or run dir."""
    target = Path(slot_or_rundir)
    lease_path = target / "lease"
    run_dir: Path | None = None
    lease_info: dict[str, str] = {}
    if lease_path.is_file():
        lease_info = newworld.key_value_file(lease_path)
        rundir_text = lease_info.get("rundir", "").strip()
        if rundir_text:
            run_dir = Path(rundir_text)
    if run_dir is None:
        if (target / "boot.log").is_file() or (target / "prefs").is_file() or (target / "launch").is_file():
            run_dir = target
        else:
            raise InspectError(f"slot directory {target} has no lease rundir or run artifacts")

    if not run_dir.is_dir():
        raise InspectError(f"resolved rundir does not exist: {run_dir}")

    rpc_socket: Path | None = None
    boot_log = run_dir / "boot.log"
    if boot_log.is_file():
        rpc_socket = rpc.socket_path_from_log(boot_log.read_text(errors="replace"))

    dump_dir: Path | None = None
    launch_path = run_dir / "launch"
    if launch_path.is_file():
        launch_kv = newworld.key_value_file(launch_path)
        env_map = _parse_env_tokens(launch_kv.get("env", ""))
        if env_map.get("NS_UI_DUMP_DIR"):
            dump_dir = Path(env_map["NS_UI_DUMP_DIR"])
    if dump_dir is None and lease_info.get("env"):
        env_map = _parse_env_tokens(lease_info["env"])
        if env_map.get("NS_UI_DUMP_DIR"):
            dump_dir = Path(env_map["NS_UI_DUMP_DIR"])

    return {
        "run_dir": run_dir,
        "rpc_socket": rpc_socket,
        "dump_dir": dump_dir,

    }


def _live_slot(run_dir: Path) -> session.LifecycleLeaseIdentity:
    """Attach to the published wrapper's process tree, never infer its PID from a log."""
    path = run_dir.parents[1] / "lease"
    lease = newworld.key_value_file(path)
    if not lease.get("label") or not lease.get("binary"):
        raise InspectError("missing slot label or binary")
    identity = session.lifecycle_lease_identity(
        path, invocation_pid=int(lease["wrapper_pid"]), invocation_start=int(lease["start"]),
        expected_binary=Path(lease["binary"]), expected_label=lease["label"],
        processes=session._host_processes())
    if identity.run_dir.resolve() != run_dir.resolve():
        raise InspectError("stale slot run directory")
    return identity


def inspection_record(snap: uidump.Snapshot, *, source: str = "offline") -> dict:
    """Retain the original evidence, including absent fields, alongside derived facts."""
    raw = snap.raw
    front = snap.front_window() if type(snap.front_index) is int else None
    if front and front.index != snap.front_index:
        front = None
    focused = []
    if front and front.active is True and front.visible is True and front.is_dialog is True:
        focused = [item.index for item in front.items
                   if item.live_state == "live" and item.live and item.live.source == "TERecord"
                   and item.live.focused is True and item.hidden is not True]
    owner = snap.foreground_process
    return {
        "schema": "inspection-v1",
        "source": source, "read_at_ns": time.time_ns(),
        "confidence": "recorded" if source == "offline" else "host-observed",
        "snapshot": raw,
        "windows_status": "observed" if "windows" in raw else "unavailable",
        "menus_status": "observed" if isinstance(raw.get("menuBar", {}).get("menus"), list)
                        else "unavailable",
        "front_window": ({key: front._d.get(key) for key in
                          ("index", "title", "active", "visible", "isDialog", "suspect")}
                         if front else None),
        "focused_item": focused[0] if len(focused) == 1 else None,
        "front_app": bytes.fromhex(owner.name_hex).decode("mac_roman") if owner else None,
        "ownership": "qualified" if owner else "unavailable",
        "selection": {"status": "unavailable", "detail": "not requested", "items": None},
        "frame": {"status": "unavailable", "detail": "not requested"},
    }


def _sample(client, foreground: bool, timeout: float) -> tuple[uidump.Snapshot, dict]:
    if not foreground:
        snap = session.RpcMailboxSnapshotTransport(client).snapshot(timeout=timeout)
        return snap, inspection_record(snap, source="rpc")
    nonce = secrets.token_hex(8)
    raw = client.ui_snapshot(nonce=nonce, ownership="foreground-v1", backends=["A"], screenshot=False)
    snap = uidump.Snapshot(raw)
    try:
        snap.foreground_process = uidump.validate_foreground(raw, nonce)
    except (process_census.CensusUnmeasured, uidump.ForegroundBudgetExpired) as exc:
        # Keep the refused sample for diagnosis. Its geometry has no process authority.
        record = inspection_record(snap, source="foreground-v1")
        record["ownership_reason"] = str(exc)
        record["confidence"] = "unqualified"
        return snap, record
    return snap, inspection_record(snap, source="foreground-v1")


def inspect_rpc(client: rpc.RpcClient, *, out: Path | None = None, foreground: bool = False,
                selection: bool = False, timeout: float = 5.0) -> dict:
    """Sample one existing connection. Never acquire control, reconnect or activate Finder."""
    if out is None:
        _, record = _sample(client, foreground, timeout)
    else:
        console = session.attach_console(client, timeout=timeout, expected_peer_pid=client.peer_pid())
        try:
            with tempfile.TemporaryDirectory(prefix="sse2e-inspect-") as tmp:
                frame = Path(tmp) / "frame.png"
                # Bracket the UI walk. A single frame can't detect a resize or generation
                # change during the walk, even when both modes have the same dimensions.
                console.capture(frame)
                binding = console.session_binding()
                snap, record = _sample(client, foreground, timeout)
                console.capture(frame, expected_binding=binding)
                screen = snap.raw.get("screen", {})
                if binding.canvas_size != (screen.get("width"), screen.get("height")):
                    raise InspectError("snapshot and native frame geometry disagree")
                record["frame"] = {"status": "observed", "source": "native", "read_at_ns": time.time_ns(),
                                   "generation": binding.generation, "path": str(out)}
                annotate_screenshot(frame, snap, out)
        except rpc.RpcError as exc:
            raise InspectError(f"native inspection refused or unavailable (requires console owner): {exc}") from exc
        finally:
            console.close()
    if selection:
        # The verdict boundary examines the outer mapping. Keep this envelope
        # diagnostic-only even when the optional request is unavailable.
        record["trust"] = rpc.GUEST_AGENT_TRUST
        if foreground and record["ownership"] != "qualified":
            record["selection"]["detail"] = "skipped after foreground refusal"
            return record
        record["confidence"] = "mixed"
        # Deliberately last. Finder can run while answering even with another app in front.
        started = time.monotonic_ns()
        try:
            result = asdict(client.guest_agent_get_finder_selection())
        except (rpc.RpcError, OSError, ValueError) as exc:
            result = {"status": "unavailable", "items": None, "detail": str(exc)}
        result.update(source="guest-agent", trust=rpc.GUEST_AGENT_TRUST, read_at_ns=time.time_ns(),
                      elapsed_ns=time.monotonic_ns() - started)
        record["selection"] = result
    return record


def render_record(record: dict) -> str:
    summary = {k: v for k, v in record.items() if k not in ("snapshot", "schema")}
    details = [f"{key}: {value!r}" if value is not None else f"{key}: unavailable"
               for key, value in summary.items()]
    return "\n".join(details) + "\n\n" + render_inspection(uidump.Snapshot(record["snapshot"]))


def fetch_snapshot_from_rpc(socket_path: Path, *, timeout: float = 5.0,
                            rpc_connect: Callable = rpc.RpcClient.connect) -> uidump.Snapshot:
    """Compatibility wrapper for plain snapshot consumers."""
    client = rpc_connect(Path(socket_path), timeout)
    try:
        return _sample(client, False, timeout)[0]
    finally:
        client.close()


def fetch_snapshot_from_dump_dir(dump_dir: Path, *, timeout: float = 5.0) -> uidump.Snapshot:
    """Read one UI snapshot via ``FilePollSnapshotTransport`` (``NS_UI_DUMP_DIR``)."""
    transport = session.FilePollSnapshotTransport(Path(dump_dir))
    return transport.snapshot(timeout=timeout)


def capture_vnc_frame(
    port: int,
    dest_path: Path,
    *,
    host: str = "127.0.0.1",
    vnc_factory: Callable[..., Any] = Vnc,
) -> Path:
    """Read-only VNC screenshot capture (never injects input)."""
    client = vnc_factory(host=host, port=port)
    try:
        client.capture(str(dest_path))
        return dest_path
    finally:
        close_fn = getattr(client, "close", None)
        if callable(close_fn):
            close_fn()


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="python -m sse2e.inspect_ui",
        description="Read-only live/offline developer UI snapshot & overlay inspector.",
    )
    p.add_argument("--json", action="store_true", help="Emit inspection-v1 JSON.")
    p.add_argument("--foreground", action="store_true", help="Request qualified Process Manager ownership via RPC.")
    p.add_argument("--selection", action="store_true", help="Query cooperative Finder selection last (may affect focus).")
    source = p.add_mutually_exclusive_group()
    source.add_argument(
        "--snapshot-json",
        type=Path,
        help="Offline raw snapshot JSON file (e.g. ns_ui.A.json or failure-bundle snapshot.json).",
    )
    source.add_argument(
        "--rpc",
        type=Path,
        help="Live C2.0 RPC Unix socket path (invokes RPC_METHOD_UI_SNAPSHOT id=17).",
    )
    source.add_argument(
        "--dump-dir",
        type=Path,
        help="Live NS_UI_DUMP_DIR directory for file-polled snapshot.",
    )
    source.add_argument(
        "--slot",
        type=Path,
        help="Live slot dir (/tmp/ss-slots/slotN) or run dir to inspect read-only.",
    )
    p.add_argument(
        "--screenshot",
        type=Path,
        help="Offline PNG/image screenshot to annotate when --out is given.",
    )
    p.add_argument(
        "--vnc-host",
        default="127.0.0.1",
        help="VNC host when capturing live screenshot for --out (default: 127.0.0.1).",
    )
    p.add_argument(
        "--vnc-port",
        type=int,
        default=None,
        help="Explicit legacy VNC capture instead of native SHM for --out.",
    )
    p.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Write an annotated PNG overlay (windows, items, MenuBar bounds) to this path.",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=5.0,
        help="Snapshot / RPC timeout in seconds (default: 5.0).",
    )
    return p


def main(
    argv: Sequence[str] | None = None,
    *,
    rpc_connect: Callable[[Path, float], Any] = rpc.RpcClient.connect,
    vnc_factory: Callable[..., Any] = Vnc,
) -> int:
    parser = build_parser()
    args = parser.parse_args(list(argv) if argv is not None else None)

    try:
        with ExitStack() as stack:
            return _run(args, parser, rpc_connect, vnc_factory, stack)
    except (OSError, ValueError, RuntimeError, KeyError, TypeError, AttributeError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


def _run(args, parser, rpc_connect, vnc_factory, stack: ExitStack) -> int:
    rpc_path, dump_dir = args.rpc, args.dump_dir
    identity = None
    if args.slot is not None:
        ep = resolve_slot_endpoints(args.slot)
        if (args.slot / "lease").exists() or ep["run_dir"].parent.name == "runs":
            identity = _live_slot(ep["run_dir"])
        rpc_path, dump_dir = ep["rpc_socket"], ep["dump_dir"]
        if dump_dir and rpc_path and not rpc_path.exists():
            rpc_path = None
        if not rpc_path and not dump_dir:
            raise InspectError("slot announced neither RPC nor NS_UI_DUMP_DIR")
    if (args.foreground or args.selection) and not rpc_path:
        raise InspectError("--foreground and --selection require live RPC")
    output = args.out
    if identity and output:
        # Publish only after revalidating the lease. A sibling private directory
        # keeps replace atomic and preserves any previous evidence on refusal.
        output.parent.mkdir(parents=True, exist_ok=True)
        staging = stack.enter_context(tempfile.TemporaryDirectory(dir=output.parent))
        output = Path(staging) / "overlay.png"
    native = output if not args.screenshot and args.vnc_port is None else None
    if native and not rpc_path:
        print("error: --out requires --screenshot, live RPC or --vnc-port", file=sys.stderr)
        return 2
    if rpc_path:
        client = rpc_connect(rpc_path, args.timeout)
        try:
            if identity and client.peer_pid() != identity.emulator_pid:
                raise InspectError("RPC peer differs from live slot emulator")
            record = inspect_rpc(client, out=native, foreground=args.foreground,
                                 selection=args.selection, timeout=args.timeout)
        finally:
            client.close()
    elif args.snapshot_json:
        raw = json.loads(args.snapshot_json.read_text(encoding="utf-8"))
        if not isinstance(raw, dict):
            raise InspectError("snapshot JSON root must be a JSON object")
        record = inspection_record(uidump.Snapshot(raw))
    elif dump_dir:
        record = inspection_record(fetch_snapshot_from_dump_dir(dump_dir, timeout=args.timeout),
                                   source="dump-dir")
    else:
        parser.print_usage(sys.stderr)
        return 2

    if args.out and not native:
        with tempfile.TemporaryDirectory(prefix="sse2e-inspect-") as tmp:
            frame = args.screenshot or capture_vnc_frame(
                args.vnc_port, Path(tmp) / "frame.png", host=args.vnc_host, vnc_factory=vnc_factory)
            record["frame"] = {"status": "unverified", "path": str(args.out),
                               "source": "offline" if args.screenshot else "vnc",
                               "read_at_ns": time.time_ns()}
            annotate_screenshot(frame, uidump.Snapshot(record["snapshot"]), output)
    if identity and _live_slot(identity.run_dir) != identity:
        raise InspectError("slot lease changed during inspection")
    if identity and output:
        output.replace(args.out)
        record["frame"]["path"] = str(args.out)
    print(json.dumps(record) if args.json else render_record(record))
    return 0


if __name__ == "__main__":
    sys.exit(main())
