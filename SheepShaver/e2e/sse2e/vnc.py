"""Thin wrapper over vncdotool's synchronous API."""
from __future__ import annotations

from pathlib import Path
import secrets
import os
import time

try:
    from twisted.internet.defer import fail
    from vncdotool import api
    from vncdotool.client import KEYMAP, VNCDoToolClient, VNCDoToolFactory
    _VNCDOTOOL_IMPORT_ERROR: ImportError | None = None
except ImportError as _exc:
    fail = None  # type: ignore[assignment]
    api = None  # type: ignore[assignment]
    KEYMAP = None  # type: ignore[assignment]
    VNCDoToolClient = object  # type: ignore[assignment,misc]
    VNCDoToolFactory = object  # type: ignore[assignment,misc]
    _VNCDOTOOL_IMPORT_ERROR = _exc

from .console_frame import (
    ConsoleFrameClient,
    ConsoleFrameError,
    ConsoleFrameHeader,
    ConsoleFrameSnapshot,
    HeldMenuCleanupError,
    RpcConsole,
    SHIFTED_PUNCTUATION,
    _NAMED_KEYCODES,
    frame_rgb_fnv1a64,
    map_display_axis,
)

if KEYMAP is None:
    KEYMAP = {
        **_NAMED_KEYCODES,
        "minus": 0x1B,
        "bslash": 0x2A,
        "slash": 0x2C,
        "scrlk": 0,
        "pause": 0,
        "sysreq": 0,
    }


# A full 640x480 response competes with the emulator's JIT and host-GPU work.
# Fifteen seconds was observed expiring on a healthy busy-host run before the
# server could publish its frame. Keep calls finite, but give one full frame the
# same bounded window as the semantic gates that consume it.
# A continuously-rendering 3D title (Deus Ex at its menu) streams framebuffer
# updates without pause, and 30s was in turn observed expiring there while the
# guest was demonstrably healthy -- the SFX probe reported `compile_matches=0`,
# so the game was NOT in its teardown scan. Keep the bounded default and let a
# run that expects a live 3D scene raise it explicitly.
VNC_CALL_TIMEOUT = float(os.environ.get("NS_E2E_VNC_CALL_TIMEOUT", "30.0"))
MENU_DRAG_MAX_STEPS = 20
MAX_RESIZE_REREQUESTS = 4
MAX_JOINED_RESIZE_RETRIES = 2


class VncReactorStopped(RuntimeError):
    """A Vnc was requested after this process already stopped vncdotool's reactor."""


def reactor_stopped() -> bool:
    """True once vncdotool's process-global Twisted reactor has run and stopped.

    Twisted's reactor cannot be restarted in one process (ReactorNotRestartable). After any
    ``api.shutdown()`` (``Vnc.close()`` defaults to it, and ``drive``/``scenario`` call it
    directly), a later ``api.connect()`` schedules its connection on a reactor that never runs
    again, so captures and input stall until a timeout instead of failing. ``_startedBefore``
    is set by ``startRunning`` and never cleared; ``running`` is cleared by ``stop``.
    """
    try:
        from twisted.internet import reactor
    except ImportError:
        return False
    return bool(getattr(reactor, "_startedBefore", False)) and not getattr(
        reactor, "running", False)


FRAME_RECEIPT_TIMEOUT = 30.0
FRAME_LIFECYCLE_UNIQUE_EXACT = 1
FRAME_LIFECYCLE_STAGE_COMPLETE = 1
FRAME_LIFECYCLE_STAGE_BAD = 2 | 4 | 8
FRAME_LIFECYCLE_STAGE_MASK_ALL = 0xF
FRAME_LIFECYCLE_FULL_STAGE_MASK_ALL = 0x1F


def _rects_cover_bounds(
    rects: tuple[tuple[int, int, int, int], ...] | list[tuple[int, int, int, int]],
    width: int,
    height: int,
) -> bool:
    """True iff the union of pixel rectangles covers [0, width) x [0, height)."""
    if width <= 0 or height <= 0 or not rects:
        return False
    clipped: list[tuple[int, int, int, int]] = []
    ys = {0, height}
    for x, y, w, h in rects:
        if w <= 0 or h <= 0:
            continue
        x0 = max(0, x)
        y0 = max(0, y)
        x1 = min(width, x + w)
        y1 = min(height, y + h)
        if x0 >= x1 or y0 >= y1:
            continue
        if x0 == 0 and y0 == 0 and x1 == width and y1 == height:
            return True
        clipped.append((x0, y0, x1, y1))
        ys.add(y0)
        ys.add(y1)
    if not clipped:
        return False
    sorted_ys = sorted(ys)
    for y_start, y_end in zip(sorted_ys, sorted_ys[1:]):
        if y_start >= y_end:
            continue
        spans = sorted(
            (x0, x1) for x0, y0, x1, y1 in clipped
            if y0 <= y_start and y1 >= y_end
        )
        covered_x = 0
        for x0, x1 in spans:
            if x0 > covered_x:
                return False
            if x1 > covered_x:
                covered_x = x1
                if covered_x >= width:
                    break
        if covered_x < width:
            return False
    return True


class _ResizeAwareClient(VNCDoToolClient):
    """VNCDoToolClient that keeps wire request bounds and coverage in sync with DesktopSize.

    vncdotool==1.3.0's updateDesktopSize() allocates a larger PIL screen but leaves
    self.width and self.height at ServerInit values, so subsequent full-frame requests
    still ask for the old rectangle (#2819). In addition, RFBClient.commitUpdate()
    fires on DesktopSize-only updates, which would save black padding before any new
    pixels arrive. Keep self.width/self.height synchronized, re-request the complete
    new dimensions whenever a resize occurs mid-capture, and record exact pixel
    rectangle coverage for fail-closed joined-receipt checks.
    """

    def __init__(self) -> None:
        super().__init__()
        self._desktop_generation: int = 0
        self._update_resized: bool = False
        self._capture_resized: bool = False
        self._resize_rerequests: int = 0
        self._update_pixel_rects: list[tuple[int, int, int, int]] = []
        self._last_update_request: tuple[int, int, int, int, bool, int] | None = None
        self._last_committed_frame: dict[str, object] | None = None
        self._last_saved_frame: dict[str, object] | None = None
        self._save_seq: int = 0

    def updateDesktopSize(self, width: int, height: int) -> None:
        super().updateDesktopSize(width, height)
        self.width = width
        self.height = height
        self._desktop_generation += 1
        self._update_resized = True
        self._capture_resized = True
        # Any pixel rectangles decoded earlier in the same FramebufferUpdate
        # belonged to the pre-resize framebuffer, not the new dimensions.
        self._update_pixel_rects.clear()
        self._last_committed_frame = None

    def framebufferUpdateRequest(
        self,
        x: int = 0,
        y: int = 0,
        width: int | None = None,
        height: int | None = None,
        incremental: bool = False,
    ) -> None:
        if width is None:
            width = self.width - x
        if height is None:
            height = self.height - y
        self._last_update_request = (
            x, y, width, height, bool(incremental), self._desktop_generation,
        )
        super().framebufferUpdateRequest(
            x=x, y=y, width=width, height=height, incremental=incremental,
        )

    def refreshScreen(self, incremental: bool = False):
        self._capture_resized = False
        self._resize_rerequests = 0
        desktop_w = int(getattr(self, "width", 0) or 0)
        desktop_h = int(getattr(self, "height", 0) or 0)
        if desktop_w <= 0 or desktop_h <= 0:
            self.deferred = None
            return fail(RuntimeError(
                f"VNC desktop has invalid dimensions {desktop_w}x{desktop_h}"
            ))
        return super().refreshScreen(incremental=incremental)

    def beginUpdate(self) -> None:
        super().beginUpdate()
        self._update_resized = False
        self._update_pixel_rects = []

    def updateRectangle(
        self, x: int, y: int, width: int, height: int, data: bytes
    ) -> None:
        super().updateRectangle(x, y, width, height, data)
        if data and width > 0 and height > 0:
            self._update_pixel_rects.append((x, y, width, height))

    def commitUpdate(self, rectangles=None) -> None:
        pixel_rects = tuple(self._update_pixel_rects)
        resized = self._update_resized
        self._update_pixel_rects = []
        self._update_resized = False

        desktop_w = int(getattr(self, "width", 0) or 0)
        desktop_h = int(getattr(self, "height", 0) or 0)
        screen_size = self.screen.size if self.screen is not None else None
        request = self._last_update_request

        if self.deferred is not None:
            if desktop_w <= 0 or desktop_h <= 0:
                d = self.deferred
                self.deferred = None
                self._resize_rerequests = 0
                self._last_committed_frame = None
                d.errback(RuntimeError(
                    f"VNC desktop reported invalid dimensions {desktop_w}x{desktop_h}"
                ))
                return
            # If DesktopSize arrived during this update, or the in-flight
            # non-incremental request used pre-resize bounds, do not accept
            # a black-padded or partial-bounds image. Re-request the full new
            # desktop dimensions and wait for its real pixel update.
            stale_bounds = (
                request is not None
                and request[4] is False
                and (
                    request[:4] != (0, 0, desktop_w, desktop_h)
                    or request[5] != self._desktop_generation
                )
            )
            if resized or stale_bounds:
                if self._resize_rerequests >= MAX_RESIZE_REREQUESTS:
                    d = self.deferred
                    self.deferred = None
                    self._resize_rerequests = 0
                    self._last_committed_frame = None
                    d.errback(RuntimeError(
                        "VNC desktop kept resizing during capture "
                        f"(exceeded {MAX_RESIZE_REREQUESTS} re-requests; "
                        f"latest={desktop_w}x{desktop_h})"
                    ))
                    return
                self._resize_rerequests += 1
                self.framebufferUpdateRequest(incremental=False)
                return

        self._resize_rerequests = 0
        requested_rect = request[:4] if request is not None else None
        requested_incremental = request[4] if request is not None else None
        requested_generation = request[5] if request is not None else None
        full_request = (
            requested_incremental is False
            and requested_rect == (0, 0, desktop_w, desktop_h)
            and requested_generation == self._desktop_generation
        )
        full_coverage = (
            desktop_w > 0
            and desktop_h > 0
            and screen_size == (desktop_w, desktop_h)
            and full_request
            and _rects_cover_bounds(pixel_rects, desktop_w, desktop_h)
        )
        self._last_committed_frame = {
            "desktop_generation": self._desktop_generation,
            "desktop_size": (desktop_w, desktop_h),
            "screen_size": screen_size,
            "requested_rect": requested_rect,
            "requested_incremental": requested_incremental,
            "pixel_rects": pixel_rects,
            "full_request": full_request,
            "full_coverage": full_coverage,
        }
        super().commitUpdate(rectangles)

    def _captureSave(self, data, fp, *args, format=None):
        result = super()._captureSave(data, fp, *args, format=format)
        self._save_seq += 1
        committed = self._last_committed_frame
        snapshot = dict(committed) if committed is not None else {}
        snapshot["save_seq"] = self._save_seq
        snapshot["resized_during_capture"] = self._capture_resized
        self._last_saved_frame = snapshot
        return result


class _VncFactory(VNCDoToolFactory):
    """VNCDoToolFactory using the resize-aware client protocol."""

    protocol = _ResizeAwareClient


class _NoCursorCaptureFactory(_VncFactory):
    """Request cursor pseudo-encoding but keep it out of framebuffer pixels."""

    nocursor = True


def parse_frame_receipt(path: Path) -> dict[str, str]:
    fields = {}
    for item in path.read_text().split():
        if "=" not in item:
            raise RuntimeError(f"malformed VNC frame receipt token: {item!r}")
        name, value = item.split("=", 1)
        if not name or not value or name in fields:
            raise RuntimeError(f"malformed/duplicate VNC frame receipt field: {name!r}")
        fields[name] = value
    required = {
        "version", "run_nonce", "capture_nonce", "request", "result",
        "width", "height", "rgb_fnv1a64", "refresh_generation",
        "lifecycle_lookup", "lifecycle_status", "lifecycle_stage_mask",
        "lifecycle_stage_flags", "lifecycle_stage_points", "copy_serial",
        "copy_packet_seq", "target_packet_seq", "target_generation",
        "src_offset", "src_pitch_pixels", "dst_offset", "dst_pitch_pixels",
        "bytes_per_pixel", "copy_width", "copy_height", "post_copy_hash",
        "scanout_hash",
        "full_stage_seen_mask", "full_stage_valid_mask", "full_stage_flags",
        "full_stage_width", "full_stage_height", "full_stage_hash",
    }
    missing = required - fields.keys()
    if missing:
        raise RuntimeError(f"incomplete VNC frame receipt: {sorted(missing)}")
    return fields


def frame_receipt_unique_exact(fields: dict[str, str]) -> bool:
    """Require a nonvacuous exact copy and completed downstream stage chain."""
    try:
        flags = int(fields["lifecycle_stage_flags"], 16)
        point_masks = [int(value, 16) for value in
                       fields["lifecycle_stage_points"].split(",")]
        widths = [int(value, 0) for value in fields["full_stage_width"].split(",")]
        heights = [int(value, 0) for value in fields["full_stage_height"].split(",")]
        full_hashes = [int(value, 16) for value in fields["full_stage_hash"].split(",")]
        post_copy_hash = int(fields["post_copy_hash"], 16)
        scanout_hash = int(fields["scanout_hash"], 16)
        receipt_width = int(fields["width"], 0)
        receipt_height = int(fields["height"], 0)
        receipt_hash = int(fields["rgb_fnv1a64"], 16)
        return (
            fields["lifecycle_lookup"] == "1" and
            int(fields["lifecycle_status"]) == FRAME_LIFECYCLE_UNIQUE_EXACT and
            (flags & FRAME_LIFECYCLE_STAGE_COMPLETE) != 0 and
            (flags & FRAME_LIFECYCLE_STAGE_BAD) == 0 and
            int(fields["lifecycle_stage_mask"], 16) == FRAME_LIFECYCLE_STAGE_MASK_ALL and
            len(point_masks) == 4 and
            all(mask == FRAME_LIFECYCLE_STAGE_MASK_ALL for mask in point_masks) and
            all(int(fields[name], 0) != 0 for name in (
                "copy_serial", "copy_packet_seq", "target_packet_seq",
                "target_generation")) and
            post_copy_hash != 0 and post_copy_hash == scanout_hash and
            int(fields["full_stage_seen_mask"], 16) == FRAME_LIFECYCLE_FULL_STAGE_MASK_ALL and
            int(fields["full_stage_valid_mask"], 16) == FRAME_LIFECYCLE_FULL_STAGE_MASK_ALL and
            int(fields["full_stage_flags"], 16) == FRAME_LIFECYCLE_STAGE_COMPLETE and
            len(widths) == len(heights) == len(full_hashes) == 5 and
            widths[0] > 0 and heights[0] > 0 and full_hashes[0] != 0 and
            # The five internal stages and the RFB receipt must describe the
            # same frame; otherwise a stale capture could pass two disjoint
            # equality checks while never proving what the client received.
            (receipt_width, receipt_height, receipt_hash) ==
            (widths[0], heights[0], full_hashes[0]) and
            all((width, height, frame_hash) ==
                (widths[0], heights[0], full_hashes[0])
                for width, height, frame_hash in zip(widths, heights, full_hashes))
        )
    except (KeyError, ValueError):
        return False


_SHIFTED_BASE = {token: base for glyph, (base, name) in SHIFTED_PUNCTUATION.items()
                 for token in (glyph, name)}


class _Keyboard:
    def __init__(self, client):
        self._client = client

    def _chord(self, name: str, *, release: bool = False) -> str:
        """Resolve and validate before a decoding error can poison the proxy's Deferred."""
        if not isinstance(name, str) or not name:
            raise ValueError(f"expected a non-empty VNC key name, got {name!r}")
        if name == "-":
            return name
        tokens = name.split("-")
        if tokens[-1] in _SHIFTED_BASE:
            base = _SHIFTED_BASE[tokens.pop()]
            if not any(t in ("shift", "lshift", "rshift") for t in tokens):
                tokens.append("shift")
            # A literal minus inside a chord is parsed as an empty key.
            tokens.append("minus" if base == "-" else base)
        tokens = ["bslash" if t == "backslash" else t for t in tokens]
        for token in tokens:
            if len(token) != 1 and token not in KEYMAP:
                raise ValueError(f"unknown VNC key {token!r} in {name!r}")
        # keyPress reverses releases itself, but keyUp emits in supplied order.
        chord = "-".join(reversed(tokens) if release else tokens)
        # vncdotool 1.3.0 applies a single-character format to the whole
        # uppercase chord (even "N-1"). Keep raw multi-key input otherwise.
        if len(tokens) > 1 and chord.isupper() and self._client.factory.force_caps:
            raise ValueError(f"unsafe uppercase chord with force_caps: {name!r}")
        return chord

    def key(self, name: str) -> None:
        self._client.keyPress(self._chord(name))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        """Type printable ASCII with explicit Shift edges.

        Assumes a US guest layout with Caps Lock off and no held modifiers.
        This wire contract does not establish guest/application consumption.
        """
        for ch in text:
            # The SDL VNC server folds A-Z keysyms to lowercase key positions;
            # only explicit Shift edges preserve case. A lowercase chord also
            # avoids vncdotool force_caps adding Shift again.
            self.key(f"shift-{ch.lower()}" if "A" <= ch <= "Z" else ch)
            if delay:
                time.sleep(delay)


class Vnc(_Keyboard):
    def guarded_keyboard(self, guard):
        """Check custody around each resolved wire keyPress, including mid-text."""
        from .nvram_lane import GuardedVnc
        return _Keyboard(GuardedVnc(self._client, guard))

    def __init__(self, host: str = "127.0.0.1", port: int = 5950,
                 *, frame_receipt_dir: Path | None = None,
                 frame_run_nonce: str | None = None):
        if _VNCDOTOOL_IMPORT_ERROR is not None or api is None:
            raise RuntimeError(
                "vncdotool/twisted is retired and not installed; use RpcConsole / console_transport='shm'"
            ) from _VNCDOTOOL_IMPORT_ERROR
        # vncdotool address form is "host::port" (note the double colon).
        # api.connect's default timeout is None (unbounded). If the emulator
        # exits between a runner liveness check and an RPC, an unbounded
        # capture/input call can otherwise strand the whole test process.
        self._frame_receipt_dir = frame_receipt_dir
        self._frame_run_nonce = frame_run_nonce
        if (frame_receipt_dir is None) != (frame_run_nonce is None):
            raise ValueError("frame receipt directory and run nonce must be paired")
        if frame_run_nonce is not None and (
                len(frame_run_nonce) != 16 or
                any(ch not in "0123456789abcdef" for ch in frame_run_nonce)):
            raise ValueError("frame run nonce must be 16 lowercase hex digits")
        # Refuse at once instead of hanging: a second runner main() in one process (the
        # 2026-10 hilite incident) inherited the first run's stopped reactor and lost every
        # capture. Run each journey in its own process, or close with shutdown_reactor=False
        # until the process's final connection.
        if reactor_stopped():
            raise VncReactorStopped(
                "vncdotool's Twisted reactor was already stopped in this process and cannot be "
                "restarted; run this journey in a fresh process, or close earlier connections "
                "with Vnc.close(shutdown_reactor=False) until the final one")
        factory = _NoCursorCaptureFactory if frame_receipt_dir is not None else _VncFactory
        self._client = api.connect(
            f"{host}::{port}", factory_class=factory, timeout=VNC_CALL_TIMEOUT)
        # Guest screen size last reported by a UI dump; None means "coordinates are
        # already canvas coordinates" (the historical behaviour).
        self._guest_geometry: tuple[int, int] | None = None

    def set_guest_geometry(self, width: int | None, height: int | None) -> None:
        """Declare the guest screen size that callers' pointer coordinates are in.

        WHY (technical): VNC pointer events are host-canvas coordinates. When the native
        ATI driver runs the guest at a smaller mode than the canvas (640x480 guest in an
        800x600 product window, "[ATI-MODE] ... (nearest-scaled)"), the emulator maps the
        canvas point back into guest space (ati_host_to_guest_point). Runners compute
        targets from UI-dump rects, which are guest coordinates, so without this the
        click lands at 0.8x the intended position (#2090: Drive Setup's Initialize button
        was missed in the golden-path install stage).
        WHY (plain): the product window stretches the Mac's screen; clicks must be
        stretched the same way.
        Identity whenever the guest size equals the VNC framebuffer size, so runners
        whose guest fills the canvas behave exactly as before. It does NOT handle an
        aspect-changing letterbox or the scale_integer pref, which no NewWorld mode we
        drive uses today.
        """
        if width and height and width > 0 and height > 0:
            self._guest_geometry = (int(width), int(height))
        else:
            self._guest_geometry = None

    def canvas_point(self, x: int, y: int) -> tuple[int, int]:
        """Convert an in-screen guest point to canvas coordinates; reject clipped targets."""
        geometry = getattr(self, "_guest_geometry", None)
        if geometry is None:
            return x, y
        guest_w, guest_h = geometry
        # UI actionability requires only rect/screen intersection, so a partly clipped
        # control can have its center outside the guest. Clamping that center would turn a
        # refused target into an unrelated edge click; preserve the fail-closed contract.
        if not (0 <= x < guest_w and 0 <= y < guest_h):
            raise ValueError(
                f"guest pointer point ({x},{y}) is outside {guest_w}x{guest_h} screen"
            )
        protocol = getattr(self._client, "protocol", None)
        canvas_w = int(getattr(protocol, "width", 0) or 0)
        canvas_h = int(getattr(protocol, "height", 0) or 0)
        if canvas_w <= 0 or canvas_h <= 0 or (canvas_w, canvas_h) == (guest_w, guest_h):
            return x, y
        return (map_display_axis(x, guest_w, canvas_w),
                map_display_axis(y, guest_h, canvas_h))

    def pointer_move(self, x: int, y: int) -> None:
        """Move to a guest-coordinate point with no settle (for waypoint sequences)."""
        self._client.mouseMove(*self.canvas_point(x, y))

    @property
    def joined_capture_enabled(self) -> bool:
        return self._frame_receipt_dir is not None

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        # VNC supplies an absolute target. OldWorld/HLE can consume it immediately, but NewWorld's
        # native Cuda bridge must converge through authentic relative ADB reports while Mac OS
        # applies acceleration (#446/#473). Let those polls observe the target before pressing;
        # otherwise a synthetic move+press in the same instant clicks the cursor's intermediate
        # position even though it converges correctly a moment later.
        self._client.mouseMove(*self.canvas_point(x, y))
        if settle:
            time.sleep(settle)
        self._client.mousePress(1)

    def move(self, x: int, y: int, settle: float = 0.2) -> None:
        """Move the authentic guest pointer without clicking."""
        self._client.mouseMove(*self.canvas_point(x, y))
        if settle:
            time.sleep(settle)

    def mouse_down(self, button: int = 1) -> None:
        self._client.mouseDown(button)

    def mouse_up(self, button: int = 1) -> None:
        self._client.mouseUp(button)

    def menu_select(self, menu_x: int, item_x: int, item_y: int,
                    *, menu_y: int = 10, settle: float = 0.4) -> None:
        """Select a classic Mac OS pull-down menu item with an authentic mouse drag."""
        menu_point = self.canvas_point(menu_x, menu_y)
        item_point = self.canvas_point(item_x, item_y)
        self._client.mouseMove(*menu_point)
        if settle:
            time.sleep(settle)
        self._client.mouseDown(1)
        if settle:
            time.sleep(settle)
        # vncdotool's default one-pixel drag pauses for 200 ms after every pixel.
        # A normal 110 px menu drag therefore exceeds our finite 15 s transport
        # timeout and strands the button in its down state. Keep the gradual,
        # human-shaped held drag, but cap it at 20 transport steps (~4 seconds).
        distance = max(abs(item_x - menu_x), abs(item_y - menu_y))
        drag_step = max(1, (distance + MENU_DRAG_MAX_STEPS - 1) // MENU_DRAG_MAX_STEPS)
        self._client.mouseDrag(*item_point, step=drag_step)
        if settle:
            time.sleep(settle)
        self._client.mouseUp(1)

    def open_menu_and_capture(self, menu_x: int, path: str,
                              *, menu_y: int = 10, settle: float = 1.5) -> None:
        """Hold a menu OPEN, screenshot it, then cancel without selecting anything.

        DISCOVER, then act. Classic menus have no fixed item coordinates -- they differ by
        Mac OS version, by which items are enabled, and by the frontmost app -- so guessing
        `item_y` produces silent mis-selections that are hard to tell from "the click did not
        register". Screenshot the open menu, read the item's y off the image, then call
        menu_select() with a coordinate you have actually seen.

        Cancels by returning to the menu TITLE before releasing, which is the classic
        gesture for "no selection": releasing over an item would choose it, and releasing
        over the desktop can dismiss into whatever is underneath.

        The long default settle is deliberate. On the NewWorld path the pointer converges
        through authentic relative ADB reports, and the measured cursor ceiling is ~740 px/s
        (#416), so a menu at the far side of the bar genuinely takes time to reach.
        """
        menu_point = self.canvas_point(menu_x, menu_y)
        self._client.mouseMove(*menu_point)
        time.sleep(settle)
        self._client.mouseDown(1)
        time.sleep(settle)
        self.capture(path)
        self._client.mouseMove(*menu_point)     # back to the title = cancel
        time.sleep(settle / 2)
        self._client.mouseUp(1)

    def held_menu_review_select(self, origin_x: int, origin_y: int, path: str,
                                review, *, settle: float = 1.5):
        """Review and select one row without breaking the authentic held gesture.

        ``review`` receives the exact captured frame path while button 1 is
        still down and must return a reviewed ``(left, top, right, bottom)``.
        The caller owns semantic/frame authentication.  This transport helper
        only guarantees that capture, review, drag and release are one gesture;
        every exceptional path returns to the authenticated origin and releases
        the button so a timeout cannot strand or accidentally select a row.
        """
        origin_point = self.canvas_point(origin_x, origin_y)
        self._client.mouseMove(*origin_point)
        if settle:
            time.sleep(settle)
        # A transport exception can arrive after the server consumed mouseDown
        # but before the client received its completion. Mark the state as
        # possibly down before issuing it so even that uncertain edge takes the
        # cancel-at-origin + mouseUp path.
        down = True
        try:
            self._client.mouseDown(1)
            if settle:
                time.sleep(settle)
            self._client.captureScreen(path)
            bounds = review(path)
            if (not isinstance(bounds, tuple) or len(bounds) != 4
                    or any(type(value) is not int for value in bounds)):
                raise ValueError("held-menu review did not return four integer bounds")
            left, top, right, bottom = bounds
            if left >= right or top >= bottom:
                raise ValueError("held-menu review returned an empty target")
            item_x, item_y = (left + right) // 2, (top + bottom) // 2
            item_point = self.canvas_point(item_x, item_y)
            distance = max(abs(item_x - origin_x), abs(item_y - origin_y))
            drag_step = max(
                1, (distance + MENU_DRAG_MAX_STEPS - 1) // MENU_DRAG_MAX_STEPS)
            self._client.mouseDrag(*item_point, step=drag_step)
            if settle:
                time.sleep(settle)
            self._client.mouseUp(1)
            down = False
            return bounds
        finally:
            if down:
                # Releasing over the title is the classic cancel gesture.
                # Both operations are attempted independently. If either one
                # fails, surface uncertainty instead of letting the caller
                # describe a review refusal as a confirmed clean cancel.
                cleanup_errors = []
                try:
                    self._client.mouseMove(*origin_point)
                except Exception as exc:
                    cleanup_errors.append(exc)
                try:
                    self._client.mouseUp(1)
                except Exception as exc:
                    cleanup_errors.append(exc)
                if cleanup_errors:
                    raise HeldMenuCleanupError(
                        "held-menu cancellation transport failed; button state is unknown"
                    ) from cleanup_errors[0]

    def open_submenu_and_capture(self, menu_x: int, item_x: int, item_y: int,
                                 path: str, *, menu_y: int = 10,
                                 settle: float = 1.5) -> None:
        """Hold a pull-down over one submenu item, capture it, then cancel."""
        menu_point = self.canvas_point(menu_x, menu_y)
        item_point = self.canvas_point(item_x, item_y)
        self._client.mouseMove(*menu_point)
        time.sleep(settle)
        self._client.mouseDown(1)
        time.sleep(settle)
        distance = max(abs(item_x - menu_x), abs(item_y - menu_y))
        drag_step = max(1, (distance + MENU_DRAG_MAX_STEPS - 1) // MENU_DRAG_MAX_STEPS)
        self._client.mouseDrag(*item_point, step=drag_step)
        time.sleep(settle)
        self.capture(path)
        self._client.mouseMove(*menu_point)
        time.sleep(settle / 2)
        self._client.mouseUp(1)

    def submenu_select(self, menu_x: int, parent_x: int, parent_y: int,
                       item_x: int, item_y: int, *, menu_y: int = 10,
                       settle: float = 1.0) -> None:
        """Select a discovered submenu item through its discovered parent."""
        guest_points = ((parent_x, parent_y), (item_x, parent_y), (item_x, item_y))
        menu_point = self.canvas_point(menu_x, menu_y)
        canvas_points = tuple(self.canvas_point(x, y) for x, y in guest_points)
        self._client.mouseMove(*menu_point)
        time.sleep(settle)
        self._client.mouseDown(1)
        time.sleep(settle)
        # Enter the submenu horizontally before moving vertically within it.
        # A diagonal path can cross the next parent row first and silently swap
        # to a different submenu (e.g. Sharpen -> Sketch in Photoshop 7).
        for (x, y), canvas_point in zip(guest_points, canvas_points):
            distance = max(abs(x - menu_x), abs(y - menu_y))
            drag_step = max(1, (distance + MENU_DRAG_MAX_STEPS - 1) // MENU_DRAG_MAX_STEPS)
            self._client.mouseDrag(*canvas_point, step=drag_step)
            time.sleep(settle)
            menu_x, menu_y = x, y
        self._client.mouseUp(1)

    def click_when_converged(self, x: int, y: int, *, settle: float = 3.0) -> None:
        """Click after giving the guest cursor time to actually ARRIVE.

        The default `click()` settle (0.2s) is tuned for the OldWorld/HLE path, which can
        consume an absolute target immediately. On NewWorld the cursor converges through
        relative ADB reports at a measured ceiling of ~740 px/s, so a long traverse can still
        be in flight after 0.2s -- and the press then lands at an intermediate position while
        the cursor arrives correctly a moment later, which reads as "the click was ignored".

        Use this for anything that must not be mis-clicked (dialog buttons, menu items).
        """
        self.click(x, y, settle=settle)

    def held_click(self, x: int, y: int, *, settle: float = 3.0,
                   hold: float = 0.35) -> None:
        """Hold a click long enough for a custom/classic event loop to sample it."""
        self._client.mouseMove(*self.canvas_point(x, y))
        time.sleep(settle)
        self._client.mouseDown(1)
        time.sleep(hold)
        self._client.mouseUp(1)

    def held_click_capture(self, x: int, y: int, path: str, *,
                           settle: float = 3.0, hold: float = 0.35) -> None:
        """Capture a custom control while its authentic button is held down."""
        self._client.mouseMove(*self.canvas_point(x, y))
        if settle:
            time.sleep(settle)
        self._client.mouseDown(1)
        try:
            if hold:
                time.sleep(hold)
            self._client.captureScreen(path)
        finally:
            # A failed busy-host capture must not strand the guest mouse down.
            self._client.mouseUp(1)

    def held_drag(self, start_x: int, start_y: int, end_x: int, end_y: int,
                  *, settle: float = 3.0, hold: float = 0.35) -> None:
        """Drag a classic control after the authentic guest pointer converges."""
        start_point = self.canvas_point(start_x, start_y)
        end_point = self.canvas_point(end_x, end_y)
        self._client.mouseMove(*start_point)
        time.sleep(settle)
        self._client.mouseDown(1)
        time.sleep(hold)
        distance = max(abs(end_x - start_x), abs(end_y - start_y))
        drag_step = max(1, (distance + MENU_DRAG_MAX_STEPS - 1) // MENU_DRAG_MAX_STEPS)
        self._client.mouseDrag(*end_point, step=drag_step)
        time.sleep(hold)
        self._client.mouseUp(1)

    def key_down(self, name: str) -> None:
        """Press and HOLD a key. Callers must pair this with key_up().

        Use this to hold a modifier across several key presses. Both
        individual keys and chords accept explicit sides such as rshift.
        """
        self._client.keyDown(self._chord(name))

    def key_up(self, name: str) -> None:
        self._client.keyUp(self._chord(name, release=True))

    def type_text_with_modifier(self, text: str, modifier: str,
                                delay: float = 0.12) -> None:
        """Type `text` with `modifier` held down for the whole run.

        `modifier` is a vncdotool key name, so it can name a side explicitly:
        'lshift'/'rshift', 'lctrl'/'rctrl', 'lalt'/'ralt', 'lmeta'/'rmeta'.
        The modifier is released even if a keystroke raises, so a failure cannot
        leave the guest with a stuck modifier for the rest of the session.
        """
        self.key_down(modifier)
        try:
            time.sleep(delay)
            for ch in text:
                self._client.keyPress(ch)
                time.sleep(delay)
        finally:
            self.key_up(modifier)
            time.sleep(delay)

    def capture(self, path: str) -> None:
        self._client.captureScreen(path)

    def capture_region(self, path: str, x: int, y: int, width: int, height: int) -> None:
        self._client.captureRegion(path, x, y, width, height)

    def capture_joined(self, path: str) -> dict[str, str]:
        """Capture one full frame and require its exact server publication receipt.

        ClientCutText and captureScreen are synchronous proxy calls on the same
        Twisted connection. Their wire order is therefore the causal handshake;
        polling the receipt only waits for displayFinished and never joins clocks.
        """
        if self._frame_receipt_dir is None or self._frame_run_nonce is None:
            raise RuntimeError("joined VNC capture was not configured")
        max_attempts = 1 + MAX_JOINED_RESIZE_RETRIES
        capture_nonce = ""
        receipt = Path()
        saved_frame: dict[str, object] | None = None
        for attempt in range(max_attempts):
            protocol = getattr(self._client, "protocol", None)
            prev_save_seq = int(getattr(protocol, "_save_seq", 0) or 0)
            capture_nonce = secrets.token_hex(8)
            receipt = self._frame_receipt_dir / (
                f"frame-receipt-{self._frame_run_nonce}-{capture_nonce}.txt")
            self._client.paste(
                f"NS-FRAME-CAPTURE/1 {self._frame_run_nonce} {capture_nonce}")
            self._client.captureScreen(path, incremental=False)
            protocol = getattr(self._client, "protocol", None)
            saved_frame = getattr(protocol, "_last_saved_frame", None)
            if (not isinstance(saved_frame, dict) or
                    int(saved_frame.get("save_seq", 0) or 0) <= prev_save_seq):
                raise RuntimeError(
                    "VNC joined capture missing full-frame protocol coverage proof")
            if saved_frame.get("resized_during_capture"):
                if attempt + 1 < max_attempts:
                    continue
                raise RuntimeError(
                    "VNC desktop kept resizing during joined capture")
            break
        if not saved_frame or not saved_frame.get("full_coverage"):
            raise RuntimeError(
                "VNC joined capture did not receive a complete frame covering "
                f"desktop bounds: {saved_frame}")
        deadline = time.monotonic() + FRAME_RECEIPT_TIMEOUT
        while not receipt.is_file() and time.monotonic() < deadline:
            time.sleep(0.01)
        if not receipt.is_file():
            raise TimeoutError(f"VNC frame receipt did not arrive for {capture_nonce}")
        fields = parse_frame_receipt(receipt)
        # LibVNCServer writes its rfbBool result verbatim: FALSE is 0 and TRUE
        # is -1, not +1. Require nonzero rather than importing C truthiness as
        # a guessed positive-integer convention.
        if fields["version"] != "2" or fields["run_nonce"] != self._frame_run_nonce or \
                fields["capture_nonce"] != capture_nonce or int(fields["result"]) == 0:
            raise RuntimeError(f"invalid VNC frame receipt: {fields}")

        # Import here so input-only VNC use remains available without Pillow.
        from PIL import Image
        with Image.open(path) as source:
            frame = source.convert("RGB")
            actual = frame_rgb_fnv1a64(frame.width, frame.height, frame.tobytes())
        expected = int(fields["rgb_fnv1a64"], 16)
        if ((int(fields["width"]), int(fields["height"])) != frame.size or
                saved_frame.get("desktop_size") != frame.size or
                saved_frame.get("requested_rect") != (0, 0, frame.width, frame.height) or
                actual != expected):
            raise RuntimeError(
                "VNC capture/receipt mismatch: "
                f"client={frame.width}x{frame.height}/{actual:016x} "
                f"server={fields['width']}x{fields['height']}/{expected:016x} "
                f"requested={saved_frame.get('requested_rect')}")
        # The server's 32-slot ring is bounded diagnostic transport, not durable
        # artifact provenance. Atomically retain the exact receipt beside its PNG
        # so filename, nonce, generation, and copy identity survive stdout loss.
        image_path = Path(path)
        sidecar = image_path.with_name(image_path.name + ".frame-receipt.txt")
        temporary = sidecar.with_name(sidecar.name + f".tmp-{capture_nonce}")
        durable = dict(fields)
        durable["png_file"] = image_path.name
        durable["client_rgb_fnv1a64"] = f"{actual:016x}"
        temporary.write_text(
            " ".join(f"{key}={value}" for key, value in durable.items()) + "\n")
        os.replace(temporary, sidecar)
        fields["receipt_sidecar"] = sidecar.name
        return fields

    def close(self, *, shutdown_reactor: bool = True) -> None:
        self._client.disconnect()
        if shutdown_reactor:
            shutdown()


def shutdown() -> None:
    """Stop vncdotool's process-global reactor after the final connection."""
    # Without this the non-daemon reactor thread keeps the process alive. Multi-boot journeys may
    # disconnect and reconnect before calling this because Twisted's reactor cannot be restarted.
    if api is not None:
        api.shutdown()
