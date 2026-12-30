"""Consumer for the guest UI introspection dump (Backend A, Plan 1).

Drives the file handshake (request -> idle service -> nonce-stamped artifacts) and parses the
window-list JSON into a queryable Snapshot. See
docs/archive/2026-06/superpowers/specs/2026-06-06-guest-ui-introspection-design.md.
"""
from __future__ import annotations

import json
import os
import sys
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Optional
from contextlib import contextmanager
from contextvars import ContextVar

_dialog_text_requests = ContextVar("uidump_dialog_text_requests", default=False)
_snapshot_lease = ContextVar("uidump_snapshot_lease", default=None)
_foreground_requests = ContextVar("uidump_foreground_requests", default=False)


class ForegroundBudgetExpired(TimeoutError):
    """The current guest request completed without a qualified foreground read.

    This is not a host polling timeout: its nonce-stamped refusal proves the
    request finished. A bounded caller may request another observation without
    overlapping an outstanding guest query; no window authority was obtained.
    """

    def __init__(self, nonce: str, receipt: dict):
        super().__init__("foreground snapshot exhausted its original request budget")
        self.nonce = nonce
        self.receipt = receipt


class SnapshotUnavailable(RuntimeError):
    """Guest UI snapshot returned snapshotStatus='UNAVAILABLE' (e.g. guest-read-refused)."""

    def __init__(self, reason: str, *, raw: dict | None = None) -> None:
        self.reason = reason
        self.raw = raw or {}
        super().__init__(f"guest UI snapshot unavailable: {reason}")


@contextmanager
def foreground_snapshots():
    """Opt this serial journey's semantic helpers into the qualified protocol.

    Other callers/threads retain read-only Backend A. The guest independently
    requires its explicit launch gate; this scope cannot arm guest execution.
    """
    token = _foreground_requests.set(True)
    try:
        yield
    finally:
        _foreground_requests.reset(token)


@contextmanager
def dialog_text_snapshots():
    """Explicit optional CPU-idle static-text request; never upgrades ordinary DITL."""
    if not _foreground_requests.get():
        raise ValueError("dialog text requires qualified foreground_snapshots")
    token = _dialog_text_requests.set(True)
    try:
        yield
    finally:
        _dialog_text_requests.reset(token)


def qualified_dialog_text(snap, dialog):
    """Consume only the authentic named producer schema, bound to this reply."""
    from .process_census import integer, psn, require
    data = snap.raw
    r = data.get("dialogText")
    require(isinstance(r, dict) and r.get("schemaVersion") == 1 and
            type(r.get("schemaVersion")) is int and r.get("source") == "GetDialogItemText" and
            r.get("nonce") == data.get("nonce") and r.get("status") == "COMPLETE" and
            r.get("complete") is True and r.get("reason") == "complete-static-text" and
            r.get("windowPtr") == dialog._d.get("ptr"),
            "authentic complete dialog text unavailable")
    owner = snap.foreground_process
    require(owner is not None and all(psn(r.get(key)) == owner.psn for key in
            ("currentBefore", "frontBefore", "frontAfter", "currentAfter")),
            "dialog text foreground identity mismatch")
    items = r.get("items")
    require(isinstance(items, list) and 1 <= len(items) <= 4,
            "dialog text item limit")
    g = r.get("guestBuffer")
    calls = 4 + 5 * len(items)
    require(isinstance(g, dict) and g.get("mode") == "guest-owned-full" and
            integer(g.get("size")) == 576 and g.get("allocationReturned") is True and
            integer(g.get("allocationErr")) == 0 and g.get("spanValid") is True and
            integer(g.get("queryCalls")) == calls and integer(g.get("exportChunks")) == 24 * (1 + calls) and
            g.get("guardsValid") is True and g.get("disposalAttempted") is True and
            g.get("disposalReturned") is True and integer(g.get("disposalErr")) == 0 and
            integer(g.get("dserrBefore")) == 0 and integer(g.get("dserrAfter")) == 0,
            "dialog text guest-buffer receipt incomplete")
    calls_receipt = r.get("apiCalls")
    sequence = ["initialize", "GetCurrentProcess", "GetFrontProcess"]
    for _ in items:
        sequence.extend(("GetDialogItem", "GetHandleSize", "GetDialogItemText", "GetDialogItem", "GetHandleSize"))
    sequence.extend(("GetFrontProcess", "GetCurrentProcess"))
    require(isinstance(calls_receipt, list) and len(calls_receipt) == calls + 1,
            "dialog text API return receipts missing")
    for call, expected in zip(calls_receipt, sequence):
        require(isinstance(call, dict) and call.get("api") == expected and call.get("returned") is True and
                call.get("memoryErr") == (0 if expected == "GetHandleSize" else None) and
                call.get("dserrAfter") == 0 and call.get("exported") is True and
                call.get("exportChunks") == 24 and call.get("sameDialogAfter") is True,
                "dialog text API return/export refused")
        raw = call.get("ownedBufferHex")
        require(isinstance(raw, str) and len(raw) == 576 * 2 and
                all(c in "0123456789abcdef" for c in raw), "dialog text full buffer export missing")
        exported = bytes.fromhex(raw)
        for offset, value in enumerate(exported):
            guarded = ((offset < 16 or 24 <= offset < 32 or 92 <= offset < 96 or
                        128 <= offset < 144 or 214 <= offset < 240) if offset < 240 else
                       (offset < 256 or 512 <= offset < 528 or 530 <= offset < 532 or offset >= 544))
            require(not guarded or value == 0xa5, "dialog text exported outside guard disagrees with receipt")
    for position, key in ((1, "currentBefore"), (2, "frontBefore"),
                          (len(calls_receipt)-2, "frontAfter"), (len(calls_receipt)-1, "currentAfter")):
        call = calls_receipt[position]
        status = call.get("rawD0Hex")
        require(isinstance(status, str) and len(status) == 8 and
                all(c in "0123456789abcdef" for c in status) and int(status,16) & 0xffff == 0,
                "dialog text Process Manager API returned an error")
        exported = bytes.fromhex(calls_receipt[position]["ownedBufferHex"])
        raw_psn = (int.from_bytes(exported[16:20], "big"), int.from_bytes(exported[20:24], "big"))
        require(raw_psn == psn(r[key]), "dialog text named PSN disagrees with authentic API output")
    pointer = g.get("ptrHex")
    require(isinstance(pointer, str) and len(pointer) == 8 and
            all(c in "0123456789abcdef" for c in pointer) and int(pointer, 16) > 0 and
            int(pointer, 16) % 4 == 0 and int(pointer, 16) + 576 <= 0x100000000,
            "dialog text owned buffer pointer invalid")
    # The producer enumerates the complete bounded static-text inventory, not
    # a caller-selected convenient question while an unrelated item is omitted.
    # The producer skips only HideDialogItem'd static items (local left >= 16384,
    # #3643), which is the snapshot's own `hidden` rule for static text. If the
    # two disagree, the lists differ and the reply is refused (fail closed).
    expected = [i.index for i in dialog.items if i.type == "staticText" and i.hidden is not True]
    require([item.get("index") for item in items] == expected,
            "dialog text inventory differs from same snapshot")
    result = []
    seen = set()
    for ordinal, item in enumerate(items):
        index = integer(item.get("index"))
        require(index not in seen and 1 <= index <= 255 and item.get("type") == 8 and
                type(item.get("type")) is int and item.get("rawType") in (8, 136) and
                type(item.get("rawType")) is int and item.get("complete") is True,
                "dialog text item identity invalid")
        seen.add(index)
        matching = [i for i in dialog.items if i.index == index and i.type == "staticText"]
        require(len(matching) == 1 and matching[0].enabled is (item["rawType"] == 8),
                "dialog text item/type flag missing from same snapshot")
        rect = item.get("rectLocal")
        require(isinstance(rect, list) and len(rect) == 4 and all(type(v) is int for v in rect) and
                rect[2] > rect[0] and rect[3] > rect[1], "dialog text rectangle invalid")
        bounds = dialog.content_bounds
        screen = data.get("screen")
        require(isinstance(screen, dict) and type(screen.get("width")) is int and
                type(screen.get("height")) is int and screen["width"] > 0 and screen["height"] > 0,
                "dialog text screen extent unavailable")
        top, left, bottom, right = rect
        translated = (bounds.left + left, bounds.top + top, bounds.left + right, bounds.top + bottom)
        observed = matching[0].rect
        require(0 <= top < bottom <= bounds.bottom - bounds.top and
                0 <= left < right <= bounds.right - bounds.left and
                0 <= translated[0] < translated[2] <= screen["width"] and
                0 <= translated[1] < translated[3] <= screen["height"] and
                translated == (observed.left, observed.top, observed.right, observed.bottom) and
                matching[0].hidden is not True and matching[0].live_state != "suspect",
                "dialog text is hidden, outside dialog, or inconsistent with same snapshot")
        handle = item.get("handlePtr")
        require(isinstance(handle, str) and len(handle) == 10 and handle.startswith("0x") and
                all(c in "0123456789abcdef" for c in handle[2:]) and int(handle,16) > 0 and
                int(handle,16) % 2 == 0, "dialog text handle invalid")
        raw = item.get("textHex")
        require(isinstance(raw, str) and len(raw) % 2 == 0 and
                all(c in "0123456789abcdef" for c in raw), "dialog text encoding invalid")
        text = bytes.fromhex(raw)
        require(len(text) == integer(item.get("length")) == integer(item.get("extent")) and
                0 < len(text) < 255 and all(c >= 32 and c != 127 for c in text) and
                not any(token in text for token in (b"^0",b"^1",b"^2",b"^3")),
                "dialog text incomplete or unresolved")
        call_base = 3 + 5 * ordinal
        before_bytes = bytes.fromhex(calls_receipt[call_base]["ownedBufferHex"])
        text_bytes = bytes.fromhex(calls_receipt[call_base + 2]["ownedBufferHex"])
        after_bytes = bytes.fromhex(calls_receipt[call_base + 3]["ownedBufferHex"])
        for exported in (before_bytes, after_bytes):
            raw_type = int.from_bytes(exported[528:530], "big")
            raw_handle = int.from_bytes(exported[532:536], "big")
            raw_rect = [int.from_bytes(exported[536+i*2:538+i*2], "big", signed=True) for i in range(4)]
            require(raw_type == item["rawType"] and raw_handle == int(handle,16) and raw_rect == rect,
                    "dialog text item output disagrees with full buffer export")
        require(text_bytes[256] == len(text) and text_bytes[257:257+len(text)] == text,
                "dialog text bytes disagree with full Str255 export")
        for size_call in (calls_receipt[call_base+1], calls_receipt[call_base+4]):
            size_hex = size_call.get("rawD0Hex")
            require(isinstance(size_hex, str) and len(size_hex) == 8 and
                    all(c in "0123456789abcdef" for c in size_hex) and int(size_hex,16) == len(text),
                    "dialog text extent disagrees with authentic GetHandleSize return")
        result.append(text.decode("mac_roman"))
    return result


def validate_foreground(data: dict, nonce: str):
    """Refuse UI geometry whose process context was not stably frontmost."""
    from .process_census import Process, integer, psn, require
    r = data.get("uiOwnership")
    require(isinstance(r, dict) and data.get("nonce") == nonce and r.get("nonce") == nonce and
            r.get("source") == "ProcessManager" and type(r.get("schemaVersion")) is int and
            r["schemaVersion"] == 1, "foreground snapshot identity unavailable")
    if r.get("status") == "UNQUALIFIED" and r.get("reason") == "foreground-budget":
        error = data.get("dserrCode", {})
        require(error.get("status") == "readable" and error.get("valueHex") == "0000" and
                error.get("source") in {"ReadMacInt16", "typed guest READ2"} and
                error.get("view") == "guest-low-memory" and
                error.get("address") == "0x00000af0",
                "foreground budget refusal lacks a clean guest-error sample")
        raise ForegroundBudgetExpired(nonce, data)
    require(r.get("status") == "QUALIFIED" and r.get("reason") == "stable-foreground",
            "foreground snapshot unavailable: " + str(r.get("reason")))
    identities = []
    for key in ("currentBefore", "frontBefore", "frontAfter", "currentAfter"):
        control = r.get(key)
        require(isinstance(control, dict) and integer(control.get("err")) == 0,
                "foreground identity query failed")
        identities.append(psn(control.get("psn")))
    require(len(set(identities)) == 1, "foreground identity changed around UI read")
    owner = Process.parse(r.get("process"))
    require(owner.psn == identities[0] and integer(r.get("infoErr")) == 0,
            "foreground process identity mismatch")
    g = r.get("guestBuffer")
    require(isinstance(g, dict) and g.get("mode") == "guest-owned-full" and
            integer(g.get("size")) == 240 and g.get("allocationReturned") is True and
            integer(g.get("allocationErr")) == 0 and g.get("spanValid") is True and
            integer(g.get("queryCalls")) == 5 and integer(g.get("exportChunks")) == 50 and
            g.get("guardsValid") is True and g.get("disposalAttempted") is True and
            g.get("disposalReturned") is True and integer(g.get("disposalErr")) == 0 and
            integer(g.get("dserrBefore")) == 0 and integer(g.get("dserrAfter")) == 0,
            "foreground guest-buffer receipt incomplete")
    pointer = g.get("ptrHex")
    require(isinstance(pointer, str) and len(pointer) == 8 and
            all(c in "0123456789abcdef" for c in pointer) and int(pointer, 16) > 0 and
            int(pointer, 16) % 4 == 0 and int(pointer, 16) + 240 <= 0x100000000,
            "foreground buffer pointer invalid")
    begin, end, ticks = integer(r.get("ticksBegin")), integer(r.get("ticksEnd")), integer(data.get("ticks"))
    require(((ticks - begin) & 0xffffffff) < 0x80000000 and
            ((end - ticks) & 0xffffffff) < 0x80000000,
            "UI read is outside foreground query window")
    error = data.get("dserrCode", {})
    require(error.get("status") == "readable" and error.get("valueHex") == "0000" and
            error.get("source") in {"ReadMacInt16", "typed guest READ2"} and error.get("view") == "guest-low-memory" and
            error.get("address") == "0x00000af0", "foreground UI guest-error sample unavailable")
    return owner


@dataclass
class Rect:
    left: int
    top: int
    right: int
    bottom: int

    @classmethod
    def from_json(cls, d: dict) -> "Rect":
        return cls(d["left"], d["top"], d["right"], d["bottom"])

    @property
    def center(self) -> tuple[int, int]:
        return ((self.left + self.right) // 2, (self.top + self.bottom) // 2)

    def intersects(self, o: "Rect") -> bool:
        return not (o.left >= self.right or o.right <= self.left
                    or o.top >= self.bottom or o.bottom <= self.top)


class AuthoredItem:
    """The DITL template's own values for one item (#1046) -- ALWAYS present, even when a live
    value overrides it for `Item.rect`/`.text`. Compare against `Item.live` to see what changed."""

    def __init__(self, d: dict):
        self.rect = Rect.from_json(d["rect"])
        self.enabled: bool = d.get("enabled", True)
        self.text: Optional[str] = d.get("text")   # None for non-text item types (icon/picture/...)


class LiveItem:
    """Best-available live state for one item (#1046). Shape depends on `.source`:
    `"ControlRecord"` -> rect/visible/hilite/value/min/max/title;
    `"ParamText"` -> text/params (which ^N were resolved)/complete;
    `"TERecord"` -> text/focused/length. Present on `Item.live` only when `Item.live_state == "live"`.
    """

    def __init__(self, d: dict):
        self.source: str = d.get("source", "")
        self.rect = Rect.from_json(d["rect"]) if "rect" in d else None
        self.visible: Optional[bool] = d.get("visible")
        self.hilite = d.get("hilite")
        self.value = d.get("value")
        self.min = d.get("min")
        self.max = d.get("max")
        self.title: Optional[str] = d.get("title")
        self.text: Optional[str] = d.get("text")
        self.params: Optional[list[int]] = d.get("params")
        self.complete: Optional[bool] = d.get("complete")
        self.focused: Optional[bool] = d.get("focused")
        self.length = d.get("length")


class PopupChoice:
    def __init__(self, d: dict):
        self.index: int = d["index"]
        self.label: str = d.get("label", "")
        self.enabled: bool = d.get("enabled", False)


class PopupInventory:
    """Authenticated Classic PopupPrivateData inventory, or an explicit fail-closed reason."""

    def __init__(self, d: dict):
        self.state: str = d.get("state", "unavailable")
        self.reason: Optional[str] = d.get("reason")
        self.menu_id = d.get("menuID")
        self.selected_index = d.get("selectedIndex")
        self.selected_label: Optional[str] = d.get("selectedLabel")
        self.menu_width = d.get("menuWidth")
        self.menu_height = d.get("menuHeight")
        self.items = [PopupChoice(it) for it in d.get("items", [])]

    @property
    def available(self) -> bool:
        return self.state == "available"


class Item:
    def __init__(self, d: dict):
        self.index: int = d["index"]
        self.type: str = d.get("type", "")
        self.rect = Rect.from_json(d["rect"])
        self.text: str = d.get("text", "")
        self.enabled: bool = d.get("enabled", True)
        self.is_default: bool = d.get("default", False)
        self.value = d.get("value")          # None unless a control
        self.hilite = d.get("hilite")        # None unless a control; 255 = dimmed
        self.has_params = d.get("hasParams", False)
        self.crect = Rect.from_json(d["crect"]) if "crect" in d else None   # deprecated alias of live.rect

        # #1046: source-labelled live item state. Every field below is None ("unknown") on a
        # pre-#1046 snapshot or fixture -- NEVER treat that absence as "actionable" or "not hidden".
        # `rect`/`text` above already prefer the live value when one exists; these expose *why*.
        # See docs/UI-INTROSPECTION.md "Live item state" for the full contract.
        self.authored: Optional[AuthoredItem] = AuthoredItem(d["authored"]) if "authored" in d else None
        self.rect_source: Optional[str] = d.get("rectSource")     # "ControlRecord" | "DITL"
        self.text_source: Optional[str] = d.get("textSource")     # "ControlRecord"|"ParamText"|"TERecord"|"DITL"
        self.live_state: Optional[str] = d.get("liveState")       # "live" | "unavailable" | "suspect"
        self.live_reason: Optional[str] = d.get("liveReason")     # set iff live_state != "live"
        self.live: Optional[LiveItem] = LiveItem(d["live"]) if "live" in d else None
        self.popup: Optional[PopupInventory] = PopupInventory(d["popup"]) if "popup" in d else None
        self.hidden: Optional[bool] = d.get("hidden")             # HideDialogItem (+16384) or live.visible=false
        self.on_screen: Optional[bool] = d.get("onScreen")        # nondegenerate rect that overlaps the screen
        self.actionable: Optional[bool] = d.get("actionable")     # control + live + !hidden + onscreen + enabled

    def __repr__(self):
        r = self.rect
        flags = ",".join(f for f, v in [("hidden", self.hidden is True), ("actionable", self.actionable is True),
                                        (self.live_state or "", self.live_state not in (None, "live"))] if v and f)
        return (f"Item[{self.index}] {self.type} {self.text!r} ({r.left},{r.top},{r.right},{r.bottom})"
                + (f" {flags}" if flags else ""))

    @property
    def checked(self) -> bool:
        """True if this is a checkbox/radio that is on (value != 0)."""
        return self.type in ("checkbox", "radio") and bool(self.value)

    @property
    def dimmed(self) -> bool:
        """True if the control is drawn inactive/dimmed (contrlHilite == 255)."""
        return self.hilite == 255


class MenuItem:
    def __init__(self, d: dict):
        self.index: int = d["index"]
        self.text: str = d.get("text", "")
        self.enabled: bool = d.get("enabled", True)
        self.cmd_key: Optional[str] = d.get("cmdKey")        # e.g. "O" for Cmd-O; None if no key
        self.submenu: Optional[int] = d.get("submenu")       # submenu menu id, or None
        self.icon_or_script: Optional[int] = d.get("iconOrScript")
        self.mark_char: Optional[int] = d.get("markChar")
        self.style: Optional[int] = d.get("style")

    @property
    def is_separator(self) -> bool:
        return self.text.strip() == "-" or self.text.startswith("(-")

    @property
    def has_cmd_key(self) -> bool:
        return isinstance(self.cmd_key, str) and len(self.cmd_key) == 1 and ord(self.cmd_key) > 0x20

    @property
    def has_submenu(self) -> bool:
        return self.submenu is not None

    @property
    def is_checked(self) -> bool:
        return self.mark_char == 0x12

    def __repr__(self):
        k = f" Cmd-{self.cmd_key}" if self.cmd_key else ""
        return f"MenuItem[{self.index}] {self.text!r}{k}{'' if self.enabled else ' (disabled)'}"


class Menu:
    def __init__(self, d: dict, *, bar_height: Optional[int] = None):
        self.id = d.get("id")
        self.title: str = d.get("title", "")
        self.enabled: bool = d.get("enabled", True)
        self.role = d.get("role")
        self.left: Optional[int] = d.get("menuLeft")
        self.width: Optional[int] = d.get("menuWidth")
        self.height: Optional[int] = d.get("menuHeight")
        self.title_right: Optional[int] = d.get("menuTitleRight")
        self._bar_height: Optional[int] = bar_height
        self.items = [MenuItem(it) for it in d.get("items", [])]

    def item(self, text: str) -> Optional[MenuItem]:
        for it in self.items:
            if it.text == text:
                return it
        return None

    @property
    def title_center_x(self) -> Optional[int]:
        if self.left is None or self.title_right is None or self.title_right <= self.left:
            return None
        return (self.left + self.title_right) // 2

    @property
    def title_bounds(self) -> Optional[Rect]:
        if self.left is None or self.title_right is None or self.title_right <= self.left:
            return None
        height = self._bar_height if (self._bar_height is not None and self._bar_height > 0) else 20
        return Rect(self.left, 0, self.title_right, height)

    @property
    def title_center(self) -> Optional[tuple[int, int]]:
        bounds = self.title_bounds
        return bounds.center if bounds is not None else None


class MenuBar:
    def __init__(self, d: dict):
        self.height: Optional[int] = d.get("height")
        self.last_right: Optional[int] = d.get("lastRight")
        self.menus = [Menu(m, bar_height=self.height) for m in d.get("menus", [])]
        self.submenus: tuple[Menu, ...] = tuple(
            Menu(m, bar_height=self.height) for m in (d.get("submenus") or ())
        )

    def menu(self, title: str) -> Optional[Menu]:
        for m in self.menus:
            if m.title == title:
                return m
        if title in ("Apple", "\x14", "\uf8ff"):
            for m in self.menus:
                if m.role == "apple":
                    return m
        return None

    def menu_by_id(self, menu_id: int) -> Optional[Menu]:
        for m in self.menus:
            if m.id == menu_id:
                return m
        return None

    def submenu(self, menu_id: int) -> Optional[Menu]:
        for sm in self.submenus:
            if sm.id == menu_id:
                return sm
        return None

    def menu_title_right(self, menu: Menu) -> Optional[int]:
        if menu.title_right is not None:
            return menu.title_right
        for idx, candidate in enumerate(self.menus):
            if candidate is menu or (menu.id is not None and candidate.id == menu.id and candidate.title == menu.title):
                if idx + 1 < len(self.menus):
                    return self.menus[idx + 1].left
                return self.last_right
        return None

    def title_bounds_for(self, menu: Menu) -> Optional[Rect]:
        if menu.left is None:
            return None
        right = self.menu_title_right(menu)
        if right is None or right <= menu.left:
            return None
        # The last left-hand menu reports the far-right application menu as its neighbour.
        # Its title really ends at lastRight; the space between is empty menu bar.
        if self.last_right is not None and menu.left < self.last_right < right:
            right = self.last_right
        height = self.height if (self.height is not None and self.height > 0) else 20
        return Rect(menu.left, 0, right, height)


class Window:
    def __init__(self, d: dict):
        self._d = d
        self.index: int = d["index"]
        self.title: str = d.get("title", "")
        self.window_class: str = d.get("windowClass", "")
        self.is_dialog: bool = d.get("isDialog", False)
        self.active: bool = d.get("active", False)
        self.visible: bool = d.get("visible", False)
        self.collapsed: bool = d.get("collapsed", False)
        self.content_bounds = Rect.from_json(d["contentBounds"])
        self.struct_bounds = Rect.from_json(d["structBounds"])
        self.suspect: bool = d.get("suspect", False)
        self.items = [Item(it) for it in d.get("items", [])]
        self.ref_con = d.get("refCon")
        self.default_item = d.get("defaultItem")
        self.role: Optional[str] = d.get("role")  # e.g. "desktop" for the Finder backdrop; None for normal windows
        # #1045: `modality` (below, via _d) is a WDEF-variant INFERENCE, not a measurement -- see
        # UI-INTROSPECTION.md 8.2. `wdef_variant` is the raw byte it was inferred from (-1 for a
        # non-dialog window); `modality_source` names the inference method. Neither field asserts
        # runtime modality by itself -- see Snapshot.front_window_is_dialog_record.
        self.wdef_variant: Optional[int] = d.get("wdefVariant")
        self.modality_source: Optional[str] = d.get("modalitySource")

    def __repr__(self):
        cb = self.content_bounds
        flags = ",".join(f for f, v in [("dialog", self.is_dialog), ("active", self.active),
                                        ("visible", self.visible), ("collapsed", self.collapsed),
                                        ("suspect", self.suspect)] if v)
        return (f"Window[{self.index}] {self.title!r} {self.window_class}/{self._d.get('modality','?')} "
                f"({cb.left},{cb.top},{cb.right},{cb.bottom})" + (f" {flags}" if flags else ""))


class Snapshot:
    def __init__(self, data: dict):
        if data.get("snapshotStatus") == "UNAVAILABLE":
            raise SnapshotUnavailable(str(data.get("snapshotReason", "read refused")), raw=data)
        self.raw = data
        self.backend: str = data.get("backend", "")
        self.nonce: str = data.get("nonce", "")
        self.foreground_process = None  # Only the qualified request consumer sets this.
        # #1045: `modal_active` is a WDEF-variant INFERENCE (see Window.wdef_variant/.modality_source
        # and UI-INTROSPECTION.md 8.2), kept for compatibility -- it is NOT the mechanical fact that
        # the guest's own `[APP]` log line's `modal=` reports (front window windowKind==2). Use
        # `front_window_is_dialog_record` for that mechanical fact; the two are free to disagree, as
        # they do on the captured Setup Assistant quit alert (#1028) -- a DialogRecord alone does not
        # assert runtime modality.
        self.modal_active: bool = data.get("modalActive", False)
        self.front_window_is_dialog_record: Optional[bool] = data.get("frontWindowIsDialogRecord")
        self.front_index: int = data.get("frontWindowIndex", -1)
        self.windows: list[Window] = [Window(w) for w in data.get("windows", [])]
        self.menu_bar = MenuBar(data["menuBar"]) if "menuBar" in data else None

    def __repr__(self):
        return (f"Snapshot(backend={self.backend} windows={len(self.windows)} "
                f"modal={self.modal_active} front={self.front_index})")

    @property
    def screen_depth(self) -> int:
        """Pixel depth of the main screen (e.g. 8, 16, 32), or 0 if unknown."""
        return (self.raw.get("screen") or {}).get("depth", 0)

    @property
    def hilite_rgb(self) -> Optional[tuple[int, int, int]]:
        """Guest low-memory HiliteRGB ($0DA0) as (r, g, b) 16-bit components, or None.

        #2681: a passive point-in-time read of the six bytes, sampled in the same request as the
        window walk. It does not say who wrote the value; QEMU mac99 reads factory lavender
        (0xcccc, 0xcccc, 0xffff). None means the snapshot predates the field or the guest RAM
        view did not cover it -- never "black". A readable sample with a malformed value raises
        rather than being coerced, so a serializer bug cannot pass as a colour.
        """
        sample = self.raw.get("hiliteRGB")
        if not isinstance(sample, dict) or sample.get("status") != "readable":
            return None
        value = sample.get("valueHex")
        if not (isinstance(value, str) and len(value) == 12 and
                all(c in "0123456789abcdef" for c in value)):
            raise ValueError(f"malformed hiliteRGB valueHex: {value!r}")
        return int(value[0:4], 16), int(value[4:8], 16), int(value[8:12], 16)

    def front_window(self) -> Optional[Window]:
        if 0 <= self.front_index < len(self.windows):
            return self.windows[self.front_index]
        return None

    def front_dialog(self) -> Optional[Window]:
        """The front window if it is a dialog, else None (the dialog accepting input right now)."""
        fw = self.front_window()
        return fw if (fw is not None and fw.is_dialog) else None

    def find(self, *, title=None, title_contains=None, window_class=None, visible=None) -> list[Window]:
        out = []
        for w in self.windows:
            if title is not None and w.title != title:
                continue
            if title_contains is not None and title_contains not in w.title:
                continue
            if window_class is not None and w.window_class != window_class:
                continue
            if visible is not None and w.visible != visible:
                continue
            out.append(w)
        return out

    def clickable(self, win: Window) -> bool:
        """True if `win` can actually receive a click right now: visible, not collapsed, and not
        sitting behind a modal dialog (windows[] is front->back z-order, so anything after the
        front modal is deactivated)."""
        if not win.visible or win.collapsed:
            return False
        if self.modal_active and not win.active:
            return False
        return True

    def click_point(self, win: "Window") -> Optional[tuple[int, int]]:
        """The (x, y) point to click `win` (its content-rect center), or None if not clickable."""
        return win.content_bounds.center if self.clickable(win) else None

    def render(self) -> str:
        """A compact human-readable layout of the snapshot (for CLI / debugging)."""
        lines = [f"Screen {self.raw.get('screen', {}).get('width', '?')}x"
                 f"{self.raw.get('screen', {}).get('height', '?')}"
                 f"  backend={self.backend}  modal={self.modal_active}  "
                 f"sys={self.raw.get('sysVersion', '?')}"]
        if not self.windows:
            lines.append("  (no windows)")
        for w in self.windows:
            cb = w.content_bounds
            front = " <- FRONT" if w.index == self.front_index else ""
            flags = " ".join(f for f, v in [("dialog", w.is_dialog), ("active", w.active),
                                            ("hidden", not w.visible), ("collapsed", w.collapsed),
                                            ("suspect", w.suspect)] if v)
            lines.append(f"  [{w.index}] {w.title!r:30} {w.window_class:8} "
                         f"({cb.left:4},{cb.top:4})-({cb.right:4},{cb.bottom:4}) "
                         f"{'CLICKABLE' if self.clickable(w) else 'blocked  '} {flags}{front}")
            for it in w.items:
                # #1046: mark HIDDEN/unavailable so a human or agent reading this cannot mistake a
                # +16384-shifted or unreadable item for a real, clickable one.
                tag = ""
                if it.hidden:
                    tag = " [HIDDEN]"
                elif it.live_state and it.live_state != "live":
                    tag = f" [{it.live_state}:{it.live_reason}]"
                elif it.actionable is True:
                    tag = " [actionable]"
                lines.append(f"      - {it.type:10} {it.text!r}{tag}")
        return "\n".join(lines)


class ProcessCensusRequest:
    """One owned, nonblocking census handshake; never overwrite a pending request.

    The caller must verify its live slot lease before and after submit/poll and
    must validate processCensus separately. Ordinary snapshot/RPC stays query-free.
    """

    def __init__(self, dump_dir):
        self.directory = Path(dump_dir)
        self.nonce = uuid.uuid4().hex
        self.request = {"nonce": self.nonce, "backends": ["A"], "screenshot": False,
                        "processes": "census-v1"}

    def submit(self) -> None:
        temporary = self.directory / f".ns_ui.req.{self.nonce}.tmp"
        temporary.write_text(json.dumps(self.request))
        try:
            # link publishes a complete file with O_EXCL-like destination
            # semantics. An unexpected producer cannot have its request replaced.
            os.link(temporary, self.directory / "ns_ui.req")
        finally:
            temporary.unlink(missing_ok=True)

    @staticmethod
    def _object(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"duplicate census reply key: {key}")
            result[key] = value
        return result

    def poll(self) -> tuple[dict, dict] | None:
        try:
            done = json.loads((self.directory / "ns_ui.done").read_text(),
                              object_pairs_hook=self._object)
            if not isinstance(done, dict) or done.get("nonce") != self.nonce:
                return None
            data = json.loads((self.directory / "ns_ui.A.json").read_text(),
                              object_pairs_hook=self._object)
        except FileNotFoundError:
            return None
        if not isinstance(data, dict) or data.get("nonce") != self.nonce:
            return None
        return done, data

    def cancel_unconsumed(self) -> None:
        path = self.directory / "ns_ui.req"
        try:
            request = json.loads(path.read_text())
            if isinstance(request, dict) and request.get("nonce") == self.nonce:
                path.unlink()
        except (OSError, ValueError):
            pass


@contextmanager
def lease_bound_snapshots(verify):
    """Keep shared UI helpers inside the current caller's live slot lease."""
    token = _snapshot_lease.set(verify)
    try:
        yield
    finally:
        _snapshot_lease.reset(token)


def snapshot(dump_dir, *, timeout: float = 5.0, poll: float = 0.05) -> Snapshot:
    verify = _snapshot_lease.get()
    if verify is None:
        return _snapshot(dump_dir, timeout=timeout, poll=poll)
    deadline = time.monotonic() + timeout
    verify()
    try:
        return _snapshot(dump_dir, timeout=max(0.0, deadline - time.monotonic()), poll=poll)
    finally:
        verify()


def retry_unavailable(dump_dir, *, timeout=5.0):
    """Retry completed guest read refusals on the same surface and budget."""
    deadline = time.monotonic() + timeout
    remaining = timeout
    refused = None
    while True:
        try:
            return snapshot(dump_dir, timeout=remaining)
        except TimeoutError as exc:
            # Silence after an owned refusal cannot authorize a legacy visual fallback.
            if refused is not None:
                raise refused from exc
            raise
        except SnapshotUnavailable as exc:
            refused = exc
            time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise


def _snapshot(dump_dir, *, timeout: float, poll: float) -> Snapshot:
    """Request a fresh snapshot and parse it. Writes a nonce'd request, then polls for ns_ui.done
    carrying that nonce. The emulator must be running with NS_UI_DUMP_DIR=<dump_dir>."""
    deadline = time.monotonic() + timeout
    d = Path(dump_dir)
    d.mkdir(parents=True, exist_ok=True)
    nonce = uuid.uuid4().hex[:8]

    # Clear any stale sentinel so we never read a prior run's result.
    done = d / "ns_ui.done"
    try:
        done.unlink()
    except FileNotFoundError:
        pass

    # Write the request atomically (temp + rename), then wait.
    req = {"nonce": nonce, "backends": ["A"], "screenshot": False}
    foreground = _foreground_requests.get()
    if foreground:
        req["ownership"] = "foreground-v1"
        if _dialog_text_requests.get():
            req["dialogText"] = "static-v1"
    tmp = d / ".ns_ui.req.tmp"
    tmp.write_text(json.dumps(req))
    os.replace(tmp, d / "ns_ui.req")

    while time.monotonic() < deadline:
        if done.exists():
            try:
                if json.loads(done.read_text()).get("nonce") == nonce:
                    data = json.loads((d / "ns_ui.A.json").read_text())
                    if data.get("nonce") == nonce:
                        snap = Snapshot(data)
                        if foreground:
                            snap.foreground_process = validate_foreground(data, nonce)
                        return snap
            except (json.JSONDecodeError, FileNotFoundError):
                pass        # mid-write; keep polling
        remaining = deadline - time.monotonic()
        if remaining > 0:
            time.sleep(min(poll, remaining))
    raise TimeoutError(f"no UI snapshot with nonce {nonce} within {timeout}s "
                       f"(is the emulator running with NS_UI_DUMP_DIR={dump_dir}?)")


def window_ready(snap, *, require_front_window=False, **criteria) -> bool:
    matches = snap.find(**criteria)
    if not require_front_window:
        return bool(matches)
    # A background document does not authorize the next keyboard action: a
    # chooser can still own input. This establishes window readiness, not its
    # application's identity; the caller must authenticate that owner separately.
    return (bool(matches) and snap.modal_active is False and
            snap.front_window_is_dialog_record is False and
            snap.front_window() in matches and snap.front_window() is not None)


def wait_for_window(dump_dir, *, title=None, title_contains=None, window_class=None,
                    require_front_window=False,
                    timeout=30.0, poll=0.5) -> "Snapshot":
    """Poll snapshots until a window matching the criteria appears; return that Snapshot.
    Requires the emulator running with NS_UI_DUMP_DIR=<dump_dir>."""
    deadline = time.monotonic() + timeout
    last_error = None
    while time.monotonic() < deadline:
        try:
            snap = snapshot(dump_dir, timeout=min(5.0, max(0.0, deadline - time.monotonic())))
        except SnapshotUnavailable as exc:
            last_error = exc
            time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
            continue
        except TimeoutError as exc:
            if last_error is None:
                last_error = exc
            break
        last_error = None
        if require_front_window and time.monotonic() >= deadline:
            break
        if window_ready(snap, title=title, title_contains=title_contains,
                        window_class=window_class,
                        **({"visible": True} if require_front_window else {}),
                        require_front_window=require_front_window):
            return snap
        time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
    raise TimeoutError(f"no window matching title={title!r} title_contains={title_contains!r} "
                       f"window_class={window_class!r} within {timeout}s"
                       + (f": {last_error}" if last_error else ""))


class WindowAbsenceUnproven(TimeoutError):
    """``wait_window_absent`` never saw enough consecutive qualifying absence samples.

    ``last`` is the final readable snapshot (None if none was read); ``present`` says whether
    the window was still listed in it, as opposed to the samples being empty/unqualified."""

    def __init__(self, message: str, last: Optional["Snapshot"], present: bool):
        super().__init__(message)
        self.last = last
        self.present = present


WINDOW_ABSENCE_SAMPLES = 2


def wait_window_absent(dump_dir, title: str, *, alive=None, timeout: float = 20.0,
                       samples: int = WINDOW_ABSENCE_SAMPLES, successor=None,
                       include_hidden: bool = False, poll: float = 0.3,
                       snapshot_timeout: float = 3.0) -> "Snapshot":
    """Return a snapshot once ``title`` has been absent for ``samples`` CONSECUTIVE qualifying
    snapshots; raise ``WindowAbsenceUnproven`` at ``timeout`` or when ``alive()`` turns False.

    WHY (technical): one snapshot without the window is not a disposal witness. During a
    window-list transition, or with the guest mid-redraw, a dump can come back with the window
    missing, or with no windows at all, and the next one lists it again. The hilite picker
    check passed on such a transient ("front window != picker") while Color Picker was still
    in the window list (2026-10). A qualifying sample is therefore one that is readable,
    lists at least one window (an empty list proves nothing), satisfies ``successor`` when
    given (the window that should be in front afterwards), and does not list ``title``. A
    window that reappears, or an unqualified sample, resets the count.

    WHY (plain): "it closed" must mean "it stayed gone while something else was clearly on
    screen", not "one read happened to miss it".

    Limits: absence is matched on the exact title; ``include_hidden=False`` (the default,
    matching the helpers this replaced) ignores a still-listed invisible window, so pass True
    when disposal, not hiding, is the claim. It does not prove the window's owner quit.
    """
    if samples < 1:
        raise ValueError("samples must be >= 1")
    deadline = time.monotonic() + timeout
    last: Optional[Snapshot] = None
    last_error = None
    present = False
    streak = 0
    while time.monotonic() < deadline and (alive is None or alive()):
        try:
            snap = snapshot(dump_dir, timeout=min(snapshot_timeout,
                                                  max(0.0, deadline - time.monotonic())))
        except (TimeoutError, SnapshotUnavailable) as exc:
            if isinstance(exc, SnapshotUnavailable) or last_error is None:
                last_error = exc
            streak = 0
            time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
            continue
        last_error = None
        last = snap
        listed = snap.find(title=title, **({} if include_hidden else {"visible": True}))
        present = bool(listed)
        qualified = (not present and bool(snap.windows)
                     and (successor is None or bool(successor(snap))))
        streak = streak + 1 if qualified else 0
        if streak >= samples:
            return snap
        time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
    why = ("still listed" if present else
           f"absence not confirmed by {samples} consecutive non-empty"
           f"{' successor' if successor is not None else ''} snapshots")
    if alive is not None and not alive():
        why += "; the emulator exited"
    if last_error:
        why += f": {last_error}"
    raise WindowAbsenceUnproven(f"window {title!r} {why} within {timeout}s", last, present)


def assert_window(snap: "Snapshot", *, title=None, title_contains=None, window_class=None) -> "Window":
    """Return the single matching window, or raise AssertionError naming what IS on screen.
    Use to gate a step on the RIGHT window/dialog actually being present."""
    matches = snap.find(title=title, title_contains=title_contains, window_class=window_class)
    if not matches:
        present = [(w.index, w.title, w.window_class) for w in snap.windows]
        raise AssertionError(f"no window matching title={title!r} title_contains={title_contains!r} "
                             f"window_class={window_class!r}; on screen: {present}")
    return matches[0]


def find_item(win: "Window", *, text=None, text_contains=None, type=None, default=None,
             actionable=None) -> "Item":
    """Return the single matching dialog item, or raise AssertionError listing the items present.

    `actionable=True` filters to items #1046 has PROVEN safe to click right now (live, unhidden,
    on-screen, undimmed, enabled, in a visible window) -- pass it when a hidden/authored-only
    match would be a false positive. Items from a pre-#1046 snapshot have `actionable is None`
    and never match `actionable=True`.
    """
    out = []
    for it in win.items:
        if text is not None and it.text != text: continue
        if text_contains is not None and text_contains not in it.text: continue
        if type is not None and it.type != type: continue
        if default is not None and it.is_default != default: continue
        if actionable is not None and it.actionable != actionable: continue
        out.append(it)
    if not out:
        raise AssertionError(f"no item text={text!r} text_contains={text_contains!r} type={type!r} "
                             f"actionable={actionable!r} in {win.title!r}; items: "
                             f"{[(i.type, i.text, i.actionable) for i in win.items]}")
    # #1155 F4: since #1046 widened the sanity bound, a HIDDEN control (+16384 / contrlVis=0) that
    # pre-#1046 was silently dropped is now emitted -- and a decoy with the SAME text as a real button
    # can precede it in the list. Matching on text alone would return that off-screen decoy (and then
    # click_item would refuse it as hidden), shadowing the real, clickable one. When several items match,
    # prefer a candidate that is not hidden and not positively non-actionable. Stable: items that are
    # equally preferred keep document order, and a `None` (undetermined) actionable is not demoted.
    # getattr-guarded so a lightweight stand-in item (no new fields) sorts as neutral, exactly as a
    # real pre-#1046 Item (hidden/actionable None) does.
    out.sort(key=lambda it: (1 if getattr(it, "hidden", None) is True else 0,
                             1 if getattr(it, "actionable", None) is False else 0))
    return out[0]


def default_button(win: "Window") -> Optional["Item"]:
    """The dialog's default button, but ONLY if #1046 has proven it actionable right now.

    Returns None rather than a hidden/dimmed/unavailable default -- the whole point of this
    feature is that automation must not blind-Return (or blind-click) a default button it cannot
    prove is real. A pre-#1046 snapshot has no `actionable` field on any item (`None`, not
    `True`), so this always returns None for one -- correct, since that vintage of snapshot
    cannot prove actionability at all.
    """
    for it in win.items:
        if it.is_default and it.actionable:
            return it
    return None


def find_menu_item(snap: "Snapshot", text: str, *, menu=None) -> "MenuItem":
    """Find a menu item by exact text (optionally within a named menu). Raises if not found.
    Use `it.cmd_key` to fire it via a Cmd-key combo over VNC."""
    if snap.menu_bar is None:
        raise AssertionError("no menu bar in snapshot")
    for m in snap.menu_bar.menus:
        if menu is not None and m.title != menu:
            continue
        for it in m.items:
            if it.text == text:
                return it
    raise AssertionError(f"no menu item {text!r}" + (f" in menu {menu!r}" if menu else "")
                         + f"; menus: {[m.title for m in snap.menu_bar.menus]}")


def sync_guest_geometry(vnc, snap: "Snapshot") -> None:
    """Tell the VNC wrapper which guest screen size `snap`'s rects are measured in.

    UI-dump rects are guest coordinates; VNC pointer events are host-canvas coordinates.
    They differ when the guest runs a smaller mode than the product window (#2090). A
    wrapper without the hook is unchanged. A dump without the screen field preserves the last
    declared geometry: absence of metadata is not evidence that guest coordinates now equal
    canvas coordinates, so resetting here could misplace a click mid-session. A fresh wrapper
    still uses identity until a snapshot declares dimensions."""
    setter = getattr(vnc, "set_guest_geometry", None)
    if setter is None:
        return
    screen = snap.raw.get("screen") if isinstance(snap.raw, dict) else None
    if isinstance(screen, dict):
        setter(screen.get("width"), screen.get("height"))


def click_item(vnc, snap: "Snapshot", win: "Window", *, settle: float = 0.2,
               **criteria) -> tuple[int, int]:
    """Click the center of the matching dialog item over VNC. Refuses if the dialog isn't clickable
    (occluded/collapsed/behind a modal), the item is disabled, or (#1046) the item is HIDDEN
    (HideDialogItem's +16384 convention) or its `actionable` is explicitly False -- naming the
    reason (`item.live_reason`/`item.live_state`) rather than clicking a coordinate that may not
    correspond to anything on screen. A pre-#1046 snapshot has `hidden`/`actionable` as None on
    every item, so neither new refusal fires there -- this call behaves exactly as before it."""
    if not snap.clickable(win):
        raise AssertionError(f"dialog {win.title!r} not clickable right now")
    it = find_item(win, **criteria)
    if not it.enabled:
        raise AssertionError(f"item {it.text!r} is disabled")
    if it.hidden:
        raise AssertionError(f"item {it.text!r} is hidden (HideDialogItem); refusing to click it")
    if it.actionable is False:
        reason = it.live_reason or it.live_state or "not actionable"
        raise AssertionError(f"item {it.text!r} is not actionable ({reason})")
    sync_guest_geometry(vnc, snap)
    vnc.click(*it.rect.center, settle=settle)
    return it.rect.center


def click_window(vnc, snap: "Snapshot", win: "Window") -> tuple[int, int]:
    """Click the center of `win` over VNC, refusing if it is not clickable (occluded/collapsed/behind
    a modal). Returns the clicked (x, y)."""
    pt = snap.click_point(win)
    if pt is None:
        raise AssertionError(f"window {win.title!r} (index {win.index}) is not clickable right now")
    sync_guest_geometry(vnc, snap)
    vnc.click(*pt)
    return pt


# --- Finder navigation -------------------------------------------------------------------
#
# Finder desktop/folder icons are NOT introspectable: they are neither windows nor
# ControlRecords, so there is no Item to click (docs/UI-INTROSPECTION.md §8.1). The only
# handle is Finder type-to-select + Command-O. That exchange is asynchronous and lossy on
# the NewWorld input path, so it must CONVERGE on the resulting window rather than trust a
# fixed sleep.

# Gap between the last type-to-select keystroke and Command-O. This one sleep is NOT
# removable by polling: Finder's selection is not observable through the window list, so
# there is nothing to converge on between the two. Measured need -- under host load a 0.5s
# gap intermittently dropped the command while the pixels showed the right item selected.
FINDER_SELECT_SETTLE = 2.0


def _confirm_open_context(dump_dir, before, deadline):
    """Repeat the qualified owner read after typing. Never retry a focus change."""
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("Finder selection exhausted the caller deadline before Open")
    after = retry_unavailable(dump_dir, timeout=remaining)
    old, new = before.front_window(), after.front_window()
    if (not qualified_finder_owner(after)
            or before.foreground_process.psn != after.foreground_process.psn
            or not after.nonce or after.nonce == before.nonce
            or _ticks(after) is None or _ticks(before) is None or _ticks(after) < _ticks(before)
            or not old or not new or not new.active or not new.visible or new.is_dialog
            or not old._d.get("ptr") or old._d["ptr"] != new._d.get("ptr")
            or old.title != new.title):
        raise AssertionError(f"Finder open refused: stale or changed keyboard context {old!r} -> {new!r}")
    if time.monotonic() >= deadline:
        raise TimeoutError("Finder focus check exhausted the caller deadline before Open")


def finder_open(vnc, name: str, *, select_settle: float = FINDER_SELECT_SETTLE,
                decision_deadline: float | None = None, before_open=None) -> None:
    """Type-to-select `name` on the Finder desktop / in the front folder, then Command-O.

    Fire-and-forget: it does NOT confirm anything opened. Prefer `finder_open_and_wait`,
    which converges on the resulting window and retries a dropped selection.
    """
    dispatch_kwargs = {}
    if decision_deadline is None:
        vnc.type_text(name, delay=0.06)
        time.sleep(select_settle)
    else:
        def remaining():
            budget = decision_deadline - time.monotonic()
            if budget <= 0:
                raise TimeoutError("Finder selection exhausted the caller deadline before Open")
            return budget

        # Lease verification can consume the remaining budget. Check again
        # inside the verified action before it hands a character or Open to VNC.
        from .nvram_lane import GuardedVnc
        if isinstance(vnc, GuardedVnc):
            dispatch_kwargs["_before_dispatch"] = remaining

        # Type-to-select has no observable acknowledgement. Keep the full settle
        # before Open or abandon the selection when the caller runs out of time.
        for ch in name:
            remaining()
            vnc.type_text(ch, **dispatch_kwargs)
            time.sleep(min(0.06, remaining()))
        time.sleep(min(select_settle, remaining()))
        remaining()
    if before_open is not None:
        before_open()
    vnc.key("super-o", **dispatch_kwargs)


# --- Self-naming open failures and the container re-issue (#2519) ------------------------
#
# A Finder open that times out used to say only "did not open X; on screen: [...]". Two golden
# shared-folder failures (#2519) then needed a read of the raw boot log to learn that Finder was
# still the qualified owner with only the Desktop on screen. These names make the failure say
# which case it is. They are classifications of ONE final snapshot against the pre-send one;
# none of them establishes WHY (key loss vs. Finder ignoring a delivered select/Cmd-O -- that
# needs NS_ADB_KEY_TRACE edges and frames, #2519 hypothesis (b)).

# Finder still the qualified foreground owner, no modal/dialog, no target window, and the
# visible window titles are the same as just before the Open: nothing observable happened.
OPEN_NOT_ACTED = "OPEN-NOT-ACTED"
# The target window IS present in the final snapshot, i.e. it appeared after the observation
# budget. Still a failure for the caller (its budget is its contract); the name says the guest
# acted late rather than not at all.
OPEN_SLOW = "OPEN-SLOW"
# Foreground owner is not the qualified Finder, its process identity changed, or a modal or
# DialogRecord is in front. Typing more filename input here could reach another application.
OWNER_CHANGED = "OWNER-CHANGED"
# Finder still owns input, but the visible window set changed to something other than the
# target (e.g. a different item was selected and opened). Not "not acted".
OPEN_OTHER_WINDOW = "OPEN-OTHER-WINDOW"
# The front window of the final snapshot is a DIFFERENT item the caller named as a sibling
# (`siblings=`), i.e. Finder acted on the Open but the type-to-select had picked another item in
# the same folder. Seen live 2026-10-19 (#2519, i2559 run1): the post-Restart open of
# 'guest523.txt' ended with SimpleText showing 'host523.txt'. Finder's type-to-select selects the
# nearest name when the typed one is not (yet) matched -- a split or partly dropped name, or a
# folder view that has not listed the item yet -- and Cmd-O then opens that neighbour. Checked
# before the owner clause because the neighbour's application legitimately owns the foreground.
# Not established: which of those three made the select miss.
OPEN_WRONG_ITEM = "OPEN-WRONG-ITEM"
# No final snapshot, or the snapshot carries no qualified owner (Backend A without the
# foreground protocol). The owner clause of the other verdicts cannot be evaluated: say so
# rather than defaulting to OPEN-NOT-ACTED.
OPEN_UNMEASURED = "OPEN-UNMEASURED"

# Hard ceiling on container re-issues. The advisory on #2519 bounds it at 2: enough to absorb a
# dropped select or Cmd-O twice in one open, small enough that a persistent failure still fails
# within the original ~30 s envelope instead of being retried into a pass.
MAX_CONTAINER_REISSUES = 2

# Wait for the target window after each Open before a re-issue is considered. Calibrated from
# the [APP] title transitions of the passing 2026-10-18 stall-hunt runs on main (retained under
# /Users/Shared/macemu/dumps/i2502-stall-hunt-20261018/run{1,3,4,5}): Finder Desktop -> 'Unix'
# on the in-boot reopen took 271/281/290/342 ticks (4.5-5.7 s), and that span ALSO contains the
# harness's desktop-focus confirmations, typing and the 2.0 s FINDER_SELECT_SETTLE, so Cmd-O ->
# window is at most ~3.4 s there. The per-open receipts this file now writes then measured 18
# passing `Unix` opens (one golden run + five stage reps, 2026-10-18, retained under
# /Users/Shared/macemu/dumps/i2519-live-20261018/): pre-send snapshot -> window-present
# snapshot took 169-276 ticks (2.8-4.6 s), again INCLUDING the ~2.3 s of typing and settle
# that precede Cmd-O. 8 s is >2x either bound, which leaves room for a qualified snapshot that
# itself takes >3 s. Neither is a Cmd-O -> window distribution (no run records the Cmd-O
# tick), and n=18 says nothing about the tail. A re-issue is still gated on a FRESH snapshot taken
# after this wait, so a window that arrives late but before that snapshot ends the loop.
CONTAINER_REISSUE_AFTER = 8.0


class FinderOpenTimeout(TimeoutError):
    """A Finder open that did not converge. Still a TimeoutError (callers' except clauses and
    exit semantics are unchanged); `.receipt` carries the classification and per-issue record."""

    def __init__(self, message: str, receipt: dict):
        super().__init__(message)
        self.receipt = receipt


def _ticks(snap) -> Optional[int]:
    if snap is None or not isinstance(getattr(snap, "raw", None), dict):
        return None
    value = snap.raw.get("ticks")
    return value if type(value) is int else None


def _owner_label(owner) -> Optional[str]:
    if owner is None:
        return None
    try:
        return bytes.fromhex(owner.name_hex).decode("mac_roman", "replace")
    except (AttributeError, ValueError):
        return "<unreadable>"


def qualified_finder_owner(snap) -> bool:
    """The same Finder identity test the pre-Open refusal applies: frontmost process is Finder
    by name, type 'FNDR' and creator 'MACS', with no modal inference and no front DialogRecord.
    Requires a qualified (foreground-v1) snapshot; Backend A alone sets no owner and fails."""
    owner = getattr(snap, "foreground_process", None)
    return (owner is not None and owner.named("Finder") and
            owner.type_hex == "464e4452" and owner.signature_hex == "4d414353" and
            snap.modal_active is False and snap.front_window_is_dialog_record is False)


def finder_desktop_only(snap) -> bool:
    """Exactly one window in the list, and it is the Finder desktop backdrop. Strict on purpose:
    an unknown role (older dump) or any second window -- even hidden -- is not 'desktop only'."""
    windows = list(getattr(snap, "windows", []) or [])
    return (len(windows) == 1 and windows[0].role == "desktop" and
            windows[0].title == "Desktop")


def _visible_titles(snap) -> list[str]:
    return sorted(w.title for w in getattr(snap, "windows", []) or [] if w.visible)


def wrong_item_title(final, *, match: dict, siblings=()) -> Optional[str]:
    """The sibling item whose window is FRONT and visible in `final`, else None. Pure.

    Requires an exact title in `siblings` that is not the target itself, and a qualified owner
    (an unowned Backend-A list is not evidence of which app opened what). A modal or front
    DialogRecord is never a wrong-item open: that is OWNER-CHANGED.
    """
    if final is None or not siblings or getattr(final, "foreground_process", None) is None:
        return None
    if final.modal_active or final.front_window_is_dialog_record:
        return None
    front = final.front_window()
    if front is None or not getattr(front, "visible", False):
        return None
    target = match.get("title")
    contains = match.get("title_contains")
    if front.title == target or (contains is not None and contains in front.title):
        return None
    return front.title if front.title in set(siblings) else None


def classify_open_failure(before, final, *, match: dict,
                          require_front_window: bool = False,
                          siblings=()) -> tuple[str, str]:
    """Name a non-converged Finder open from the pre-send and final snapshots.

    Returns (verdict, reason). Pure: no guest I/O. `before` may be None (legacy, unqualified
    navigation takes no pre-send snapshot). What this does NOT establish: whether the keys
    reached Finder, or whether the select or the Cmd-O was the half that was lost.
    `siblings` (optional) names other items in the same folder; their window in front is
    OPEN-WRONG-ITEM rather than OWNER-CHANGED / OPEN-OTHER-WINDOW.
    """
    if final is None:
        return OPEN_UNMEASURED, "no final UI snapshot"
    if window_ready(final, **match, **({"visible": True} if require_front_window else {}),
                    require_front_window=require_front_window):
        return OPEN_SLOW, "target window present in the final snapshot (after the budget)"
    if final.modal_active or final.front_window_is_dialog_record:
        return OWNER_CHANGED, (f"modal={final.modal_active} "
                               f"frontDialogRecord={final.front_window_is_dialog_record}")
    owner = getattr(final, "foreground_process", None)
    if owner is None:
        return OPEN_UNMEASURED, "final snapshot has no qualified foreground owner"
    wrong = wrong_item_title(final, match=match, siblings=siblings)
    if wrong is not None:
        return OPEN_WRONG_ITEM, (f"sibling {wrong!r} opened in front under "
                                 f"{_owner_label(owner)!r} instead of the target")
    if not qualified_finder_owner(final):
        return OWNER_CHANGED, f"foreground owner is {_owner_label(owner)!r}, not qualified Finder"
    prior = getattr(before, "foreground_process", None)
    if prior is not None and getattr(prior, "psn", None) != getattr(owner, "psn", None):
        return OWNER_CHANGED, "Finder process identity (PSN) changed across the Open"
    titles = _visible_titles(final)
    if before is not None and titles != _visible_titles(before):
        return OPEN_OTHER_WINDOW, f"visible windows changed to {titles}, not the target"
    if before is None and not finder_desktop_only(final):
        return OPEN_UNMEASURED, f"no pre-send snapshot to compare windows {titles} against"
    return OPEN_NOT_ACTED, "qualified Finder still owns input; no window change after Open"


def _next_failure_stem(failure_dir: Path, name: str) -> Path:
    slug = "".join(c if c.isalnum() else "-" for c in name).strip("-") or "item"
    index = 1
    while (failure_dir / f"open-failure-{index:02d}-{slug}.json").exists():
        index += 1
    return failure_dir / f"open-failure-{index:02d}-{slug}"


def _raise_open_failure(vnc, *, name, described, attempts_text, open_sent, before, final,
                        final_error, match, require_front_window, issues, started,
                        failure_dir, record, forced=None, siblings=()) -> None:
    """Classify, persist the receipt (when asked), and raise FinderOpenTimeout."""
    verdict, reason = forced or classify_open_failure(
        before, final, match=match, require_front_window=require_front_window,
        siblings=siblings)
    present = ([(w.title, w.window_class) for w in final.windows] if final is not None
               else f"unavailable ({final_error or 'guest did not service a snapshot'})")
    receipt = {
        "schemaVersion": 1, "target": name, "expectedWindow": described,
        "outcome": "FAIL", "verdict": verdict, "reason": reason, "openSent": open_sent,
        "preSendTicks": _ticks(before), "giveUpTicks": _ticks(final),
        "elapsedSeconds": round(time.monotonic() - started, 3),
        "finalWindows": present if isinstance(present, list) else None,
        "finalOwner": _owner_label(getattr(final, "foreground_process", None)),
        "issues": issues,
        "claimBoundary": ("classification of the final UI snapshot against the pre-send one; "
                          "does not establish key delivery or which of select/Cmd-O was lost"),
    }
    if verdict == OPEN_WRONG_ITEM:
        receipt["wrongItem"] = wrong_item_title(final, match=match, siblings=siblings)
    if failure_dir is not None:
        failure_dir = Path(failure_dir)
        failure_dir.mkdir(parents=True, exist_ok=True)
        stem = _next_failure_stem(failure_dir, name)
        files = {}
        try:
            vnc.capture(str(stem.with_suffix(".png")))
            files["screenshot"] = str(stem.with_suffix(".png"))
        except Exception as error:  # a failed capture must not mask the open failure
            files["screenshotError"] = f"{type(error).__name__}: {error}"
        if final is not None:
            stem.with_suffix(".txt").write_text(final.render() + "\n")
            files["snapshot"] = str(stem.with_suffix(".txt"))
        receipt["artifacts"] = files
        stem.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
        receipt["receiptPath"] = str(stem.with_suffix(".json"))
    if record is not None:
        record.append(receipt)
    ticks = f"ticks pre-send={receipt['preSendTicks']} give-up={receipt['giveUpTicks']}"
    where = f"; receipt={receipt['receiptPath']}" if "receiptPath" in receipt else ""
    raise FinderOpenTimeout(
        f"Finder did not open {name!r} (expected window {described}) after {attempts_text} "
        f"(Open sent={open_sent}); on screen: {present}; verdict={verdict} ({reason}); "
        f"{ticks}{where}", receipt)


def _finder_open_reissuing(vnc, dump_dir, name, *, match, described, select_settle, attempts,
                           reissue, reissue_after, timeout, alive, failure_dir, record):
    """Qualified container open with at most `reissue` guarded re-issues (#2519).

    After each Open, wait `reissue_after` for the target (the last Open waits `timeout`). On a
    miss, take a FRESH qualified snapshot. The target present there ends the loop (a late
    window, recorded LATE-PASS). Otherwise re-issue Esc + select + Cmd-O ONLY when that snapshot
    is qualified Finder, Desktop the only window, and no modal -- the one state in which a
    second select can address only the desktop. Every other state fails immediately with its
    classification: a re-issue is never used to push past a state it was not designed for, so
    it cannot turn a real failure into a pass. A pass after a re-issue is recorded, not hidden.

    Not established by a pass after re-issue: why the first Open was not acted on.
    Residual risk: a window that appears between the fresh snapshot and the re-typed select
    would receive the select; a re-issued pass therefore also requires the target to be the
    FRONT window under qualified Finder, or it fails as OWNER-CHANGED.
    """
    from .process_census import CensusUnmeasured

    started = time.monotonic()
    issues: list[dict] = []

    def fail(before, final, *, error=None, forced=None):
        _raise_open_failure(
            vnc, name=name, described=described,
            attempts_text=(f"{len(issues)} Open issue(s) "
                           f"({max(0, len(issues) - 1)}/{reissue} re-issues)"),
            open_sent=bool(issues), before=before, final=final, final_error=error,
            match=match, require_front_window=False, issues=issues, started=started,
            failure_dir=failure_dir, record=record, forced=forced)

    def fresh(budget):
        try:
            return retry_unavailable(dump_dir, timeout=budget), None
        except (TimeoutError, OSError, SnapshotUnavailable, CensusUnmeasured) as error:
            return None, str(error)

    # Same pre-send envelope as the qualified legacy loop: up to `attempts` owned observations
    # of `timeout` each. A missing reply never authorises typing.
    before = error = None
    for _ in range(attempts):
        if alive is not None and not alive():
            raise TimeoutError(f"emulator exited while opening {name!r} (before any Open)")
        before, error = fresh(timeout)
        if before is not None:
            break
    if before is None:
        fail(None, None, error=error)
    if window_ready(before, visible=True, **match):
        if record is not None:
            record.append({"target": name, "outcome": "PASS", "issues": [],
                           "note": "target already present before any Open"})
        return before
    if not qualified_finder_owner(before):
        raise AssertionError("Finder open refused: keyboard owner is not qualified Finder")
    for issue in range(reissue + 1):
        if alive is not None and not alive():
            raise TimeoutError(f"emulator exited while opening {name!r} "
                               f"(issue {issue + 1}/{reissue + 1})")
        if issue > 0:
            # Clear any partial type-to-select buffer, then select again. Same macro as the
            # first issue; only the guard above authorised it.
            vnc.key("esc")
            time.sleep(0.5)
        entry = {"issue": issue, "preSendTicks": _ticks(before),
                 "preSendState": "qualified-finder-desktop-only" if finder_desktop_only(before)
                 else "qualified-finder", "sentAtSeconds": round(time.monotonic() - started, 3)}
        deadline = time.monotonic() + timeout
        finder_open(vnc, name, select_settle=select_settle,
                    before_open=lambda: _confirm_open_context(dump_dir, before, deadline))
        issues.append(entry)
        last = issue == reissue
        try:
            snap = wait_for_window(dump_dir, timeout=timeout if last else reissue_after, **match)
        except TimeoutError:
            snap = None
        if snap is not None:
            entry.update(observedTicks=_ticks(snap), state="TARGET-PRESENT", outcome="PASS")
            if issue > 0:
                # See the docstring's residual risk: a re-issued select must not have opened
                # something else in front of the target.
                front = snap.front_window()
                if not (qualified_finder_owner(snap) and front is not None and
                        front.title == match.get("title")):
                    entry["outcome"] = "FAIL"
                    fail(before, snap, forced=(OWNER_CHANGED,
                         "target present after re-issue but not front under qualified Finder"))
            if record is not None:
                record.append({"target": name, "outcome": "PASS", "issues": issues})
            return snap
        final, error = fresh(timeout)
        verdict, reason = classify_open_failure(before, final, match=match)
        entry.update(observedTicks=_ticks(final), state=verdict, reason=reason)
        if verdict == OPEN_SLOW:
            entry["outcome"] = "LATE-PASS"
            if record is not None:
                record.append({"target": name, "outcome": "PASS", "issues": issues})
            return final
        eligible = (verdict == OPEN_NOT_ACTED and final is not None and
                    qualified_finder_owner(final) and finder_desktop_only(final))
        if last or not eligible:
            entry["outcome"] = "FAIL"
            fail(before, final, error=error)
        entry["outcome"] = "REISSUE"
        before = final
    raise AssertionError("unreachable: the re-issue loop always returns or raises")


def finder_open_and_wait(vnc, dump_dir, name: str, *, window_title: str | None = None,
                         title_contains: str | None = None,
                         attempts: int = 3, timeout: float = 15.0,
                         select_settle: float = FINDER_SELECT_SETTLE,
                         close_stale_front: bool = False,
                         parent_title: str | None = None,
                         require_front_window: bool = False,
                         alive=None,
                         failure_dir=None,
                         record: Optional[list] = None,
                         container_reissue: int = 0,
                         reissue_after: float = CONTAINER_REISSUE_AFTER,
                         decision_deadline: float | None = None,
                         siblings=()) -> "Snapshot":
    """Open a Finder item by name and return the Snapshot in which its window is present.

    Converges: after Command-O this polls for the named window instead of sleeping a fixed
    settle, so it returns as soon as the window exists and only spends `timeout` when the
    open genuinely failed. Legacy navigation retries selection with Escape between
    attempts. Foreground-qualified navigation sends at most one Open, then spends
    remaining attempts observing: a delayed launch can transfer ownership mid-retry.

    Match the resulting window with EITHER `window_title` (exact, defaults to `name`) or
    `title_contains` (substring) -- the latter for documents that open in an application
    whose window title decorates the filename.

    `alive` is an optional zero-arg predicate -- return False to abort early, e.g.
    `lambda: proc.poll() is None`, so a dead emulator fails fast and is reported as an exit
    rather than as a Finder problem.

    `close_stale_front` adds a recovery step: on a miss, if some window that is neither the
    target nor `parent_title` is frontmost, it is closed (Command-W) before retrying,
    because type-to-select addresses the FRONT window's contents. **Pass `parent_title`
    whenever you are opening an item INSIDE a folder** -- that folder is legitimately front
    and must not be closed, or every later attempt types at whatever is behind it and can
    never converge. Off by default: closing a window unasked is destructive.

    `require_front_window` additionally requires the visible matching window at the
    front, a false modal inference and explicit false DialogRecord ownership. This
    does not establish a document class or actual runtime modality; it never dismisses
    a dialog. The caller still authenticates the application before further input.

    CAVEAT: by default this converges on the window EXISTING, not on it being newly opened or
    frontmost. If a window with that title is already open from an earlier step, the first
    poll succeeds even when Command-O was dropped. Close or disambiguate before calling if
    that distinction matters to the step that follows.

    Raises TimeoutError naming what IS on screen. Since #2519 it is a `FinderOpenTimeout`
    (a TimeoutError subclass) whose message ends with a classification -- OPEN-NOT-ACTED,
    OPEN-SLOW, OWNER-CHANGED, OPEN-OTHER-WINDOW or OPEN-UNMEASURED (see the constants above)
    -- and the guest ticks of the pre-send and give-up snapshots. Exit semantics are unchanged.

    `failure_dir` (opt-in): on a non-converged open, write a VNC screenshot, the final snapshot
    render and a JSON receipt there. `record` (opt-in): a list this call appends one dict to,
    on pass or fail, so a caller can put every open in its own receipt.

    `container_reissue` (opt-in, 1..MAX_CONTAINER_REISSUES): for VOLUME/FOLDER opens by exact
    title under foreground_snapshots() only. Re-issues Esc + select + Cmd-O after
    `reissue_after` with no window, and only from the qualified-Finder, Desktop-only, no-modal
    state; any other state fails at once. See `_finder_open_reissuing`. Default 0 keeps the
    original behaviour for every existing caller.

    `siblings` (opt-in, classification only): exact titles of other items in the same folder.
    A failure whose final front window is one of them is named OPEN-WRONG-ITEM and the receipt
    carries `wrongItem`. This sends no input and changes no pass/fail outcome; recovering from
    it is the caller's decision.
    """
    if window_title is not None and title_contains is not None:
        raise ValueError("pass window_title or title_contains, not both")
    if decision_deadline is not None and (attempts != 1 or container_reissue or close_stale_front):
        raise ValueError("decision_deadline supports a single open without recovery input")
    expected = window_title or name
    match = ({"title_contains": title_contains} if title_contains is not None
             else {"title": expected})
    described = f"contains {title_contains!r}" if title_contains is not None else repr(expected)

    def _exited(attempt):
        return (f"emulator exited while opening {name!r} "
                f"(attempt {attempt}/{attempts})")

    qualified = _foreground_requests.get()
    if container_reissue:
        # Opt-in only, and only for the case it was designed for (#2519): opening a volume or
        # folder by exact title under the qualified protocol. A document or application open
        # (title_contains / require_front_window callers) launches something that can take
        # keyboard ownership mid-retry, so a re-issue there could type into the new app.
        if not 0 < container_reissue <= MAX_CONTAINER_REISSUES:
            raise ValueError(f"container_reissue must be 1..{MAX_CONTAINER_REISSUES}")
        if not qualified:
            raise ValueError("container_reissue requires foreground_snapshots(): the guard "
                             "needs a qualified Finder owner")
        if title_contains is not None or require_front_window or close_stale_front:
            raise ValueError("container_reissue is only for exact-title container opens")
        return _finder_open_reissuing(
            vnc, dump_dir, name, match=match, described=described,
            select_settle=select_settle, attempts=attempts, reissue=container_reissue,
            reissue_after=reissue_after, timeout=timeout, alive=alive,
            failure_dir=failure_dir, record=record)
    from .process_census import CensusUnmeasured

    started = time.monotonic()
    observation_error = None
    before = None
    open_sent = False
    opens = 0

    def passed(snap):
        if record is not None:
            record.append({"target": name, "outcome": "PASS", "opensSent": opens,
                           "preSendTicks": _ticks(before), "observedTicks": _ticks(snap)})
        return snap
    for attempt in range(attempts):
        if alive is not None and not alive():
            raise TimeoutError(_exited(attempt + 1))
        deadline = time.monotonic() + timeout
        if decision_deadline is not None:
            deadline = min(deadline, decision_deadline)
            if time.monotonic() >= deadline:
                raise TimeoutError("Finder open deadline exhausted")
        if qualified and not open_sent:
            # Authenticate before the only input macro. After Open, even a fresh
            # Finder snapshot cannot authorize a retry: the pending launch may
            # transfer focus while typing and deliver Command-O to the editor.
            # The owned full ProcessManager reply can arrive after three
            # seconds on a live Finder (including immediately after Restart).
            # Use this attempt's existing budget, not a separate short cutoff
            # or a reset deadline. A missing reply never authorizes typing.
            try:
                before = retry_unavailable(dump_dir, timeout=max(0.0, deadline - time.monotonic()))
            except TimeoutError:
                if decision_deadline is not None:
                    raise
                continue
            if time.monotonic() >= deadline:
                raise TimeoutError("Finder ownership observation exhausted the open attempt")
            if window_ready(before, visible=True, **match,
                            require_front_window=require_front_window):
                return passed(before)
            owner = before.foreground_process
            if (owner is None or not owner.named("Finder") or
                    owner.type_hex != "464e4452" or owner.signature_hex != "4d414353" or
                    before.modal_active or before.front_window_is_dialog_record):
                raise AssertionError("Finder open refused: keyboard owner is not qualified Finder")
            if time.monotonic() >= deadline:
                raise TimeoutError("Finder ownership observation exhausted the open attempt")
        if not qualified or not open_sent:
            check = (lambda: _confirm_open_context(dump_dir, before, deadline)) if qualified else None
            finder_open(vnc, name, select_settle=select_settle,
                        **({"before_open": check} if qualified else {}),
                        **({"decision_deadline": deadline} if decision_deadline is not None else {}))
            open_sent = True
            opens += 1
        try:
            remaining = max(0.0, deadline - time.monotonic()) if qualified or decision_deadline is not None else timeout
            return passed(wait_for_window(dump_dir, timeout=remaining, **match,
                                          require_front_window=require_front_window))
        except TimeoutError as exc:
            if decision_deadline is not None:
                observation_error = exc
                break
            if qualified:
                # No speculative Escape/close after ownership may have changed.
                # Remaining attempts only observe within their original budgets.
                continue
            if close_stale_front:
                try:
                    front = retry_unavailable(dump_dir, timeout=10.0).front_window()
                except (TimeoutError, OSError):
                    front = None
                # Never close the folder we are typing INTO -- it is supposed to be front.
                keep = ("Desktop", expected, parent_title)
                if front is not None and front.title not in keep:
                    vnc.key("super-w")
                    time.sleep(1.0)
            # Type-to-select can miss while Finder is settling after a modal closes.
            # Escape clears partial selection/search state; the next attempt re-measures.
            vnc.key("esc")
            time.sleep(1.0)
    # Report the real cause: a dead emulator must not be described as a Finder failure.
    if alive is not None and not alive():
        raise TimeoutError(_exited(attempts))
    # The final snapshot doubles as the classification input (#2519). A qualified owned reply
    # can exceed 3 s; a caller that opted into failure artifacts gets the 10 s envelope of the
    # other owned observations so its verdict is less often OPEN-UNMEASURED. Everyone else
    # keeps the original 5 s, so no existing caller's failure path gets slower.
    final = final_error = None
    try:
        budget = 10.0 if qualified and failure_dir is not None else 5.0
        if decision_deadline is not None:
            budget = min(budget, decision_deadline - time.monotonic())
        if budget > 0:
            final = retry_unavailable(dump_dir, timeout=budget)
        else:
            final_error = "caller deadline exhausted"
    except (TimeoutError, OSError, SnapshotUnavailable, CensusUnmeasured) as error:
        final_error = f"guest did not service a snapshot: {error}"
    if observation_error is not None:
        final_error = f"{observation_error}; {final_error}" if final_error else str(observation_error)
    # Legacy (unqualified) navigation re-sends Esc + select + Cmd-O per attempt; qualified
    # navigation sends one Open and then only observes. Only issue 0 has a pre-send snapshot.
    issues = [{"issue": i, "preSendTicks": _ticks(before) if i == 0 else None,
               "outcome": "FAIL"} for i in range(opens)]
    _raise_open_failure(
        vnc, name=name, described=described, attempts_text=f"{attempts} observation attempts",
        open_sent=open_sent, before=before, final=final, final_error=final_error, match=match,
        require_front_window=require_front_window, issues=issues, started=started,
        failure_dir=failure_dir, record=record, siblings=siblings)


def _main(argv=None) -> int:
    import argparse
    p = argparse.ArgumentParser(prog="python -m sse2e.uidump",
                                description="Snapshot and print the live guest window tree.")
    p.add_argument("dump_dir", nargs="?", default=os.environ.get("NS_UI_DUMP_DIR"),
                   help="dump dir (default: $NS_UI_DUMP_DIR). The emulator must be running with "
                        "NS_UI_DUMP_DIR set to this directory.")
    p.add_argument("--timeout", type=float, default=10.0)
    args = p.parse_args(argv)
    if not args.dump_dir:
        print("error: give a dump_dir or set NS_UI_DUMP_DIR", file=sys.stderr)
        return 2
    try:
        snap = retry_unavailable(args.dump_dir, timeout=args.timeout)
    except (TimeoutError, SnapshotUnavailable) as e:
        print(str(e), file=sys.stderr)
        return 1
    print(snap.render())
    return 0


if __name__ == "__main__":
    sys.exit(_main())
