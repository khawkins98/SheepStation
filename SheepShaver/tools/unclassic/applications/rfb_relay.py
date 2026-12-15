"""Host RFB 003.008 terminator and framed virtio-serial MUX relay for UnClassic v3."""

from __future__ import annotations

import os
import re
import selectors
import socket
import struct
import threading
import time
from collections import deque
from dataclasses import dataclass, field

import numpy as np

from mousepad.profiles import MUX_MANIFEST
from records import record as print

# Constants frozen in SheepShaver/src/include/unclassic_abi_v3.h
UC3_MAX_SESSIONS = 32
UC3_MIN_WIDTH = 64
UC3_MAX_WIDTH = 2048
UC3_MIN_HEIGHT = 64
UC3_MAX_HEIGHT = 2048
UC3_MAX_RFB_WIDTH = 2048
UC3_MAX_RFB_HEIGHT = 2048

UC3_CLOSE_APP_EXIT_OK = 0
UC3_CLOSE_ERROR = 1
UC3_CLOSE_APP_FAILED = 2
UC3_CLOSE_TRANSPORT_EOF = 3
UC3_MAX_APP_ID_LEN = 64
UC3_CLIP_MAX_BYTES = 65536
UC3_HOST_MAX_FRAME = 64 * 1024 * 1024
UC3_HOST_HDR_LEN = 8
UC3_MUX_HDR_LEN = 12
UC3_MUX_MAX_PAYLOAD = 1024 * 1024

# Uc3HostMsgType
UC3H_OPEN = 1
UC3H_FRAME = 2
UC3H_RESIZED = 3
UC3H_CLOSED = 4
UC3H_PRESENT = 5
UC3H_FOCUS = 6
UC3H_INPUT = 7
UC3H_RESIZE = 8
UC3H_CLIP_PUT = 9
UC3H_CLIP_ARM_COPY = 10
UC3H_CLIP_DATA = 11
UC3H_PAUSE = 12
UC3H_CLOSE = 13
UC3H_MENU = 14
UC3H_REFRESH = 15

UC3H_FRAME_FULL = 1 << 0
UC3H_FRAME_DEPTH16 = 1 << 1
UC3H_PRESENT_DROPPED = 1 << 0

APP_ID_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{0,63}$")

UC3H_MSG_MAX_LEN = {
    UC3H_OPEN: 14 + UC3_MAX_APP_ID_LEN,
    UC3H_PRESENT: 4,
    UC3H_FOCUS: 1,
    UC3H_INPUT: 10,
    UC3H_RESIZE: 6,
    UC3H_CLIP_PUT: UC3_CLIP_MAX_BYTES,
    UC3H_CLIP_ARM_COPY: 0,
    UC3H_PAUSE: 1,
    UC3H_CLOSE: 0,
    UC3H_MENU: 1,
    UC3H_REFRESH: 0,
}

MAX_RFB_BUF_BYTES = 18 * 1024 * 1024
MAX_RFB_RECTS_PER_UPDATE = 4096
MAX_DIRTY_RECTS = 64
MAX_CLIENTS = UC3_MAX_SESSIONS + 8
MAX_CLIENT_OUT_BYTES = 20 * 1024 * 1024
MAX_TOTAL_OUT_BYTES = 64 * 1024 * 1024
MAX_AGGREGATE_FB_BYTES = 128 * 1024 * 1024
MAX_CLIENT_IN_BYTES = UC3_HOST_HDR_LEN + UC3_CLIP_MAX_BYTES + 65536
MAX_MUX_OUT_BYTES = 8 * 1024 * 1024
PRE_OPEN_TIMEOUT_S = 5.0
CLOSE_DRAIN_TIMEOUT_S = 2.0
RESET_ACK_TIMEOUT_S = 6.0
RESIZE_TIMEOUT_S = 3.0

# Uc3InputKind
UC3_INPUT_KEY_DOWN = 1
UC3_INPUT_KEY_UP = 2
UC3_INPUT_MODIFIERS = 3
UC3_INPUT_POINTER_MOVE = 4
UC3_INPUT_POINTER_BUTTON = 5
UC3_INPUT_POINTER_WHEEL = 6
UC3_INPUT_RELEASE_ALL = 7
UC3_INPUT_MENU = 8

# Classic EventRecord.modifiers bitmasks
UC3_MOD_CMD = 0x0100
UC3_MOD_SHIFT = 0x0200
UC3_MOD_ALPHA_LOCK = 0x0400
UC3_MOD_OPTION = 0x0800
UC3_MOD_CONTROL = 0x1000
UC3_MOD_RIGHT_SHIFT = 0x2000
UC3_MOD_RIGHT_OPTION = 0x4000
UC3_MOD_RIGHT_CONTROL = 0x8000

# Classic Uc3ButtonMask
UC3_BTN_LEFT = 1 << 0
UC3_BTN_RIGHT = 1 << 1
UC3_BTN_MIDDLE = 1 << 2

# Uc3MuxFlags
UC3_MUX_DATA = 0x0001
UC3_MUX_OPEN = 0x0002
UC3_MUX_READY = 0x0004
UC3_MUX_CLOSE = 0x0008
UC3_MUX_ERROR = 0x0010
UC3_MUX_RESET_ACK = 0x0020
UC3_MUX_HELLO = 0x0040
UC3_MUX_QUARANTINED = 0x0080

# RFB encoding / message constants (RFC 6143)
RFB_VERSION_38 = b"RFB 003.008\n"
RFB_SEC_NONE = 1

RFB_C2S_SET_PIXEL_FORMAT = 0
RFB_C2S_SET_ENCODINGS = 2
RFB_C2S_FB_UPDATE_REQ = 3
RFB_C2S_KEY_EVENT = 4
RFB_C2S_POINTER_EVENT = 5
RFB_C2S_CLIENT_CUT_TEXT = 6
RFB_C2S_SET_DESKTOP_SIZE = 251

RFB_S2C_FB_UPDATE = 0
RFB_S2C_SET_CMAP = 1
RFB_S2C_BELL = 2
RFB_S2C_SERVER_CUT_TEXT = 3

RFB_ENC_RAW = 0
RFB_ENC_COPYRECT = 1
RFB_ENC_DESKTOP_SIZE = -223
RFB_ENC_LAST_RECT = -224
RFB_ENC_EXTENDED_DESKTOP_SIZE = -308

# X11 KeySyms for modifiers & special keys
XK_SHIFT_L = 0xFFE1
XK_CONTROL_L = 0xFFE3
XK_ALT_L = 0xFFE9

_ADB_LETTERS = {
    0x00: "a", 0x01: "s", 0x02: "d", 0x03: "f", 0x04: "h", 0x05: "g",
    0x06: "z", 0x07: "x", 0x08: "c", 0x09: "v", 0x0B: "b", 0x0C: "q",
    0x0D: "w", 0x0E: "e", 0x0F: "r", 0x10: "y", 0x11: "t", 0x1F: "o",
    0x20: "u", 0x22: "i", 0x23: "p", 0x25: "l", 0x26: "j", 0x28: "k",
    0x2D: "n", 0x2E: "m",
}

_ADB_SHIFTED_PAIRS = {
    0x0A: ("`", "~"),
    0x12: ("1", "!"), 0x13: ("2", "@"), 0x14: ("3", "#"), 0x15: ("4", "$"),
    0x17: ("5", "%"), 0x16: ("6", "^"), 0x1A: ("7", "&"), 0x1C: ("8", "*"),
    0x19: ("9", "("), 0x1D: ("0", ")"), 0x1B: ("-", "_"), 0x18: ("=", "+"),
    0x21: ("[", "{"), 0x1E: ("]", "}"), 0x2A: ("\\", "|"), 0x29: (";", ":"),
    0x27: ("'", '"'), 0x2B: (",", "<"), 0x2F: (".", ">"), 0x2C: ("/", "?"),
    0x32: ("`", "~"),
}

_ADB_SPECIAL = {
    0x24: 0xFF0D,  # Return
    0x30: 0xFF09,  # Tab
    0x31: 0x0020,  # Space
    0x33: 0xFF08,  # BackSpace
    0x35: 0xFF1B,  # Escape
    0x3B: 0xFF51,  # Left (SheepShaver Quartz mapping)
    0x3C: 0xFF53,  # Right
    0x3D: 0xFF54,  # Down
    0x3E: 0xFF52,  # Up
    0x41: 0xFFAE,  # KP_Decimal
    0x43: 0xFFAA,  # KP_Multiply
    0x45: 0xFFAB,  # KP_Add
    0x47: 0xFF7F,  # Num_Lock
    0x4B: 0xFFAF,  # KP_Divide
    0x4C: 0xFF8D,  # KP_Enter
    0x4E: 0xFFAD,  # KP_Subtract
    0x51: 0xFFBD,  # KP_Equal
    0x52: 0xFFB0,  # KP_0
    0x53: 0xFFB1,  # KP_1
    0x54: 0xFFB2,  # KP_2
    0x55: 0xFFB3,  # KP_3
    0x56: 0xFFB4,  # KP_4
    0x57: 0xFFB5,  # KP_5
    0x58: 0xFFB6,  # KP_6
    0x59: 0xFFB7,  # KP_7
    0x5B: 0xFFB8,  # KP_8
    0x5C: 0xFFB9,  # KP_9
    0x60: 0xFFC2,  # F5
    0x61: 0xFFC3,  # F6
    0x62: 0xFFC4,  # F7
    0x63: 0xFFC0,  # F3
    0x64: 0xFFC5,  # F8
    0x65: 0xFFC6,  # F9
    0x67: 0xFFC8,  # F11
    0x6D: 0xFFC7,  # F10
    0x6F: 0xFFC9,  # F12
    0x72: 0xFF63,  # Insert / Help
    0x73: 0xFF50,  # Home
    0x74: 0xFF55,  # Page_Up
    0x75: 0xFFFF,  # Delete
    0x76: 0xFFC1,  # F4
    0x77: 0xFF57,  # End
    0x78: 0xFFBF,  # F2
    0x79: 0xFF56,  # Page_Down
    0x7A: 0xFFBE,  # F1
    0x7B: 0xFF51,  # Left (ADB standard)
    0x7C: 0xFF53,  # Right
    0x7D: 0xFF54,  # Down
    0x7E: 0xFF52,  # Up
}


def adb_to_keysym(mac_vkey: int, modifiers: int) -> int | None:
    """Translate an ADB virtual keycode + raw modifiers to an X11 KeySym.

    Never uses Option-mutated MacRoman characters from EventRecord.
    """
    shift = bool(modifiers & (UC3_MOD_SHIFT | UC3_MOD_RIGHT_SHIFT))
    alpha_lock = bool(modifiers & UC3_MOD_ALPHA_LOCK)
    if mac_vkey in _ADB_LETTERS:
        ch = _ADB_LETTERS[mac_vkey]
        return ord(ch.upper() if (shift ^ alpha_lock) else ch)
    if mac_vkey in _ADB_SHIFTED_PAIRS:
        unshifted, shifted = _ADB_SHIFTED_PAIRS[mac_vkey]
        return ord(shifted if shift else unshifted)
    return _ADB_SPECIAL.get(mac_vkey)


def mac_buttons_to_rfb(buttons: int) -> int:
    """Map Classic Uc3ButtonMask (L=1, R=2, M=4) to RFC 6143 button mask (L=1, M=2, R=4)."""
    rfb = 0
    if buttons & UC3_BTN_LEFT:
        rfb |= 1 << 0
    if buttons & UC3_BTN_MIDDLE:
        rfb |= 1 << 1
    if buttons & UC3_BTN_RIGHT:
        rfb |= 1 << 2
    return rfb


def normalize_pixels(patch: np.ndarray, pixel_depth: int) -> bytes:
    """Convert XRGB8888 LE ([B, G, R, X]) patch (H, W, 4) to Classic QuickDraw format."""
    if pixel_depth == 32:
        out = np.empty(patch.shape, dtype=np.uint8)
        out[..., 0] = 0xFF
        out[..., 1:] = patch[..., 2::-1]
        return out.tobytes()
    if pixel_depth == 16:
        r5 = (patch[..., 2].astype(np.uint16) >> 3) << 10
        g5 = (patch[..., 1].astype(np.uint16) >> 3) << 5
        b5 = patch[..., 0].astype(np.uint16) >> 3
        return (r5 | g5 | b5).astype(">u2").tobytes()
    raise ValueError(f"unsupported pixel depth {pixel_depth}")


def pack_host_msg(msg_type: int, payload: bytes = b"", flags: int = 0) -> bytes:
    if len(payload) > UC3_HOST_MAX_FRAME:
        raise ValueError("host frame exceeds limit")
    return struct.pack(">HHI", msg_type, flags, len(payload)) + payload


def pack_mux_frame(channel_id: int, epoch: int, flags: int, payload: bytes = b"") -> bytes:
    if len(payload) > UC3_MUX_MAX_PAYLOAD:
        raise ValueError("mux payload exceeds limit")
    return struct.pack(">HIHI", channel_id, epoch, flags, len(payload)) + payload


def _truncate_utf8(text: bytes, max_bytes: int) -> bytes:
    """Ensure valid UTF-8 and bound byte length on codepoint boundaries."""
    decoded = text[: max_bytes + 4].decode("utf-8", "replace")
    encoded = decoded.encode("utf-8")
    if len(encoded) <= max_bytes:
        return encoded
    return encoded[:max_bytes].decode("utf-8", "ignore").encode("utf-8")


@dataclass
class ScreenInfo:
    screen_id: int
    x: int
    y: int
    width: int
    height: int
    flags: int


def coalesce_rects(
    rects: list[tuple[int, int, int, int]],
    fb_w: int,
    fb_h: int,
    max_rects: int = 32,
) -> list[tuple[int, int, int, int]]:
    """Clip dirty rectangles to framebuffer bounds, deduplicate, and bound area/count."""
    clipped: list[tuple[int, int, int, int]] = []
    for x, y, w, h in rects:
        x0 = max(0, x)
        y0 = max(0, y)
        x1 = min(fb_w, x + w)
        y1 = min(fb_h, y + h)
        if x1 > x0 and y1 > y0:
            clipped.append((x0, y0, x1 - x0, y1 - y0))
    if not clipped:
        return []
    deduped = list(dict.fromkeys(clipped))
    total_area = sum(w * h for _, _, w, h in deduped)
    if len(deduped) > max_rects or (len(deduped) > 1 and total_area > (fb_w * fb_h * 3) // 4):
        min_x = min(r[0] for r in deduped)
        min_y = min(r[1] for r in deduped)
        max_x = max(r[0] + r[2] for r in deduped)
        max_y = max(r[1] + r[3] for r in deduped)
        return [(min_x, min_y, max_x - min_x, max_y - min_y)]
    return deduped


def _rfb_set_pixel_format_32le() -> bytes:
    # 32bpp, depth=24, big_endian=0, true_color=1, RGB888 at shifts 16, 8, 0 -> [B, G, R, X].
    return struct.pack(">BBBBBBBBHHHBBBBBB", RFB_C2S_SET_PIXEL_FORMAT, 0, 0, 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0, 0, 0, 0)


def _rfb_set_encodings() -> bytes:
    encodings = (
        RFB_ENC_RAW,
        RFB_ENC_COPYRECT,
        RFB_ENC_EXTENDED_DESKTOP_SIZE,
        RFB_ENC_DESKTOP_SIZE,
        RFB_ENC_LAST_RECT,
    )
    return struct.pack(">BBH", RFB_C2S_SET_ENCODINGS, 0, len(encodings)) + struct.pack(
        f">{len(encodings)}i", *encodings
    )


def _rfb_fb_update_req(incremental: int, x: int, y: int, w: int, h: int) -> bytes:
    return struct.pack(">BBHHHH", RFB_C2S_FB_UPDATE_REQ, incremental, x, y, w, h)


def _rfb_key_event(down: bool, keysym: int) -> bytes:
    return struct.pack(">BBHI", RFB_C2S_KEY_EVENT, 1 if down else 0, 0, keysym)


def _rfb_pointer_event(buttons: int, x: int, y: int) -> bytes:
    return struct.pack(">BBHH", RFB_C2S_POINTER_EVENT, buttons, x, y)


def _rfb_client_cut_text(data: bytes) -> bytes:
    return struct.pack(">BBHI", RFB_C2S_CLIENT_CUT_TEXT, 0, 0, len(data)) + data


def _rfb_set_desktop_size(width: int, height: int, screens: list[ScreenInfo]) -> bytes:
    if not screens:
        screens = [ScreenInfo(0, 0, 0, width, height, 0)]
    buf = bytearray(struct.pack(">BBHHBB", RFB_C2S_SET_DESKTOP_SIZE, 0, width, height, len(screens), 0))
    for i, scr in enumerate(screens):
        sw = width if i == 0 else scr.width
        sh = height if i == 0 else scr.height
        buf.extend(struct.pack(">IHHHHI", scr.screen_id, scr.x, scr.y, sw, sh, scr.flags))
    return bytes(buf)


@dataclass
class RfbSession:
    """Terminates RFB 003.008 for one UnClassic v3 channel and bridges to uc3."""

    channel_id: int
    epoch: int
    session_id: int
    generation: int
    app_id: str
    width: int
    height: int
    pixel_depth: int
    send_mux: callable
    send_uc3: callable

    # Protocol & framebuffer state
    mux_ready: bool = False
    rfb_buf: bytearray = field(default_factory=bytearray)
    rfb_stage: str = "version"  # version -> sec_types -> sec_result -> server_init -> running
    fb: np.ndarray | None = None
    fb_w: int = 0
    fb_h: int = 0
    fb_bytes: int = 0
    reserved_fb_bytes: int = 0
    reserve_fb: callable = None
    over_budget_server_size: tuple[int, int] | None = None
    over_budget_retry_at: float = 0.0
    over_budget_retry_delay: float = 0.0
    guest_size: tuple[int, int] = (0, 0)
    guest_depth: int = 32
    recovery_active: bool = False
    recovery_wait_guest_size: tuple[int, int] | None = None
    recovery_offer_guest_size: tuple[int, int] | None = None
    recovery_guest_deadline: float = 0.0
    recovery_guest_rejected_size: tuple[int, int] | None = None
    recovery_restore_target: tuple[int, int] | None = None
    recovery_fresh_mask: np.ndarray | None = None
    recovery_present_rev: int | None = None
    ambiguous_resize_bytes: int = 0
    ambiguous_resize_until: float = 0.0
    screens: list[ScreenInfo] = field(default_factory=list)
    has_server_screens: bool = False
    _fbu_remaining: int | None = None
    _fbu_pixels_seen: int = 0
    _fbu_resized: tuple[int, int] | None = None
    _fbu_pending_rect: tuple[int, int, int, int, int] | None = None

    # Credit, resize & pause / dirty-rect coalescing
    paused: bool = False
    rfb_update_in_flight: bool = False
    need_full_frame: bool = True
    pending_credit_rev: int | None = None
    pending_credit_seq: int = 0
    resize_seq: int = 0
    desired_size: tuple[int, int] = (0, 0)
    desired_seq: int = 0
    pending_resize: tuple[int, int, int] | None = None
    pending_resize_deadline: float = 0.0
    inflight_resize: tuple[int, int, int, float] | None = None
    revision: int = 0
    dirty_rects: list[tuple[int, int, int, int]] = field(default_factory=list)
    dirty_full: bool = False
    has_pixels: bool = False

    # Input tracking
    held_mods: set[int] = field(default_factory=set)
    pressed_keys: dict[int, int] = field(default_factory=dict)
    pointer_x: int = 0
    pointer_y: int = 0
    pointer_buttons: int = 0
    focused: bool = False

    # Clipboard quarantine (explicit Copy/Paste only)
    clip_copy_armed_until: float = 0.0
    clip_req_id: int = 0

    def __post_init__(self) -> None:
        self.desired_size = (self.width, self.height)
        self.guest_size = (self.width, self.height)
        self.guest_depth = self.pixel_depth

    # Metrics (useful for tests & diagnostics)
    fb_requests_sent: int = 0
    dropped_server_cut_count: int = 0
    frames_emitted: int = 0
    frame_bytes_emitted: int = 0
    release_all_count: int = 0
    pause_transitions: int = 0
    closed: bool = False
    trace: bool = field(default_factory=lambda: os.environ.get("UC3_TRACE") == "1")

    def _emit_mux(self, flags: int, payload: bytes = b"") -> None:
        if not self.closed:
            self.send_mux(self.channel_id, self.epoch, flags, payload)

    def _emit_rfb(self, data: bytes) -> None:
        self._emit_mux(UC3_MUX_DATA, data)

    def on_mux_ready(self) -> None:
        """Called when Linux emits UC3_MUX_READY; RFB stream begins."""
        self.mux_ready = True

    def on_mux_data(self, chunk: bytes) -> None:
        if self.closed or not chunk:
            return
        if not self.mux_ready:
            raise ValueError("RFB data received before UC3_MUX_READY")
        if len(self.rfb_buf) + len(chunk) > MAX_RFB_BUF_BYTES:
            raise ValueError("RFB receive buffer overflow")
        self.rfb_buf.extend(chunk)
        self._pump_rfb()

    def _pump_rfb(self) -> None:
        buf = self.rfb_buf
        while not self.closed:
            if self.rfb_stage == "version":
                if len(buf) < 12:
                    return
                ver = bytes(buf[:12])
                del buf[:12]
                if ver != RFB_VERSION_38:
                    raise ValueError(f"unsupported RFB version: {ver!r}")
                self._emit_rfb(RFB_VERSION_38)
                self.rfb_stage = "sec_types"
            elif self.rfb_stage == "sec_types":
                if len(buf) < 1:
                    return
                n = buf[0]
                if n == 0:
                    if len(buf) < 5:
                        return
                    rlen = struct.unpack_from(">I", buf, 1)[0]
                    if rlen > 4096:
                        raise ValueError(f"oversized RFB security reason: {rlen}")
                    if len(buf) < 5 + rlen:
                        return
                    reason = bytes(buf[5 : 5 + rlen]).decode("utf-8", "replace")
                    raise ValueError(f"RFB security refused: {reason}")
                if len(buf) < 1 + n:
                    return
                types = bytes(buf[1 : 1 + n])
                del buf[: 1 + n]
                if RFB_SEC_NONE not in types:
                    raise ValueError(f"RFB None auth unavailable: {list(types)}")
                self._emit_rfb(bytes([RFB_SEC_NONE]))
                self.rfb_stage = "sec_result"
            elif self.rfb_stage == "sec_result":
                if len(buf) < 4:
                    return
                res = struct.unpack_from(">I", buf, 0)[0]
                del buf[:4]
                if res != 0:
                    raise ValueError(f"RFB security failed: {res}")
                self._emit_rfb(b"\x01")  # ClientInit(shared=1)
                self.rfb_stage = "server_init"
            elif self.rfb_stage == "server_init":
                if len(buf) < 24:
                    return
                w, h = struct.unpack_from(">HH", buf, 0)
                name_len = struct.unpack_from(">I", buf, 20)[0]
                if name_len > 65536:
                    raise ValueError("oversized RFB desktop name")
                if len(buf) < 24 + name_len:
                    return
                del buf[: 24 + name_len]
                self._init_fb(w, h)
                self.rfb_stage = "running"
                self._emit_rfb(_rfb_set_pixel_format_32le() + _rfb_set_encodings())
                if self.pending_resize is not None:
                    pw, ph, _pseq = self.pending_resize
                    if (pw, ph) == (w, h):
                        self.pending_resize = None
                        self.pending_resize_deadline = 0.0
                        self.desired_size = (w, h)
                        self.width, self.height = w, h
                        self.dirty_full = True
                        self.need_full_frame = True
                    elif not self.has_server_screens:
                        self.pending_resize_deadline = time.monotonic() + RESIZE_TIMEOUT_S
                elif (w, h) != (self.width, self.height) or (w, h) != self.guest_size:
                    self._offer_guest_geometry(w, h)
                self._maybe_send_resize()
                self._maybe_request_update()
            elif self.rfb_stage == "running":
                if not self._parse_server_msg():
                    return

    def _sync_fb_reservation(self, extra_bytes: int = 0) -> bool:
        now = time.monotonic()
        if self.ambiguous_resize_until > 0.0 and now >= self.ambiguous_resize_until:
            self.ambiguous_resize_bytes = 0
            self.ambiguous_resize_until = 0.0
        candidates = [self.fb_bytes, extra_bytes]
        if self.pending_resize is not None:
            candidates.append(self.pending_resize[0] * self.pending_resize[1] * 4)
        if self.inflight_resize is not None:
            candidates.append(self.inflight_resize[0] * self.inflight_resize[1] * 4)
        if self.ambiguous_resize_bytes > 0 and now < self.ambiguous_resize_until:
            candidates.append(self.ambiguous_resize_bytes)
        target = max(candidates)
        if target == self.reserved_fb_bytes:
            return True
        if self.reserve_fb is not None and not self.reserve_fb(self.reserved_fb_bytes, target):
            return False
        self.reserved_fb_bytes = target
        return True

    def _refuse_resize_recoverable(self, tag: str, w: int, h: int, seq: int, depth: int) -> None:
        print("UC3_RESIZE_REFUSED", self.channel_id, self.epoch, tag, 0, f"{w}x{h}", flush=True)
        rw = self.fb_w if self.fb_w > 0 else self.width
        rh = self.fb_h if self.fb_h > 0 else self.height
        self.resize_seq = seq
        self.desired_size = (rw, rh)
        self.desired_seq = seq
        self.pending_resize = None
        self.pending_resize_deadline = 0.0
        self.width, self.height = rw, rh
        if depth != self.pixel_depth:
            self.pixel_depth = depth
        self.dirty_full = True
        self.need_full_frame = True
        self._sync_fb_reservation()
        self.send_uc3(pack_host_msg(UC3H_RESIZED, struct.pack(">HHH", rw, rh, 0)))
        self._maybe_emit_frame()

    def release_resources(self) -> None:
        self.closed = True
        self._fbu_remaining = None
        self._fbu_pending_rect = None
        self.pending_resize = None
        self.inflight_resize = None
        self.over_budget_server_size = None
        self.over_budget_retry_at = 0.0
        self.over_budget_retry_delay = 0.0
        self.recovery_active = False
        self.recovery_wait_guest_size = None
        self.recovery_offer_guest_size = None
        self.recovery_guest_deadline = 0.0
        self.recovery_guest_rejected_size = None
        self.recovery_restore_target = None
        self.recovery_fresh_mask = None
        self.recovery_present_rev = None
        self.ambiguous_resize_bytes = 0
        self.ambiguous_resize_until = 0.0
        self.dirty_rects.clear()
        self.pending_credit_rev = None
        self.fb = None
        self.fb_w = 0
        self.fb_h = 0
        self.fb_bytes = 0
        if self.reserved_fb_bytes and self.reserve_fb is not None:
            self.reserve_fb(self.reserved_fb_bytes, 0)
        self.reserved_fb_bytes = 0

    def _recovery_blocks_input(self) -> bool:
        return self.over_budget_server_size is not None or self.recovery_active

    def _begin_recovery_fresh_mask(self, w: int, h: int) -> None:
        self.has_pixels = False
        self.dirty_full = True
        self.need_full_frame = True
        self.recovery_present_rev = None
        self.recovery_fresh_mask = np.zeros((h, w), dtype=bool)

    def _offer_guest_geometry(self, rw: int, rh: int, now: float | None = None) -> None:
        """Offer a server geometry to Classic, gating frames and edits on confirmation."""
        t = time.monotonic() if now is None else now
        needs_confirm = (rw, rh) != self.guest_size and (
            self.recovery_active
            or rw > self.guest_size[0]
            or rh > self.guest_size[1]
            or (rw * rh) > (self.guest_size[0] * self.guest_size[1])
        )
        if needs_confirm:
            if (
                self.recovery_wait_guest_size == (rw, rh)
                and self.recovery_offer_guest_size == self.guest_size
                and self.recovery_guest_deadline > 0.0
                and (self.width, self.height) == (rw, rh)
            ):
                return
        elif (
            (self.width, self.height) == (rw, rh)
            and self.desired_size == (rw, rh)
            and self.recovery_wait_guest_size is None
        ):
            return
        self.desired_size = (rw, rh)
        self.desired_seq = self.resize_seq
        self.width, self.height = rw, rh
        self.dirty_full = True
        if not self.has_pixels or self.recovery_fresh_mask is not None:
            self.need_full_frame = True
        if needs_confirm:
            self.recovery_active = True
            self.recovery_wait_guest_size = (rw, rh)
            self.recovery_offer_guest_size = self.guest_size
            self.recovery_guest_deadline = t + RESIZE_TIMEOUT_S
            self.recovery_present_rev = None
            self.release_all()
            self.clip_copy_armed_until = 0.0
            self.clip_req_id = 0
        else:
            self.recovery_wait_guest_size = None
            self.recovery_offer_guest_size = None
            self.recovery_guest_deadline = 0.0
        if self.trace:
            print("TRACE_RESIZED", self.channel_id, f"{rw}x{rh}", flush=True)
        self.send_uc3(pack_host_msg(UC3H_RESIZED, struct.pack(">HHH", rw, rh, 0)))

    def _init_fb(self, w: int, h: int) -> bool:
        if not (UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT):
            raise ValueError(f"invalid RFB framebuffer geometry {w}x{h}")
        if w == self.fb_w and h == self.fb_h and self.fb is not None:
            if self.over_budget_server_size is not None:
                self.over_budget_server_size = None
                self.over_budget_retry_at = 0.0
                self.over_budget_retry_delay = 0.0
                self.recovery_restore_target = None
                self.recovery_guest_rejected_size = None
                self.recovery_wait_guest_size = None
                self.recovery_offer_guest_size = None
                self.recovery_guest_deadline = 0.0
                self.recovery_active = True
                self._begin_recovery_fresh_mask(w, h)
            self.ambiguous_resize_bytes = 0
            self.ambiguous_resize_until = 0.0
            return True
        if self.recovery_restore_target is not None and (w, h) != self.recovery_restore_target:
            if self.fb is None:
                raise ValueError(f"cannot reject initial RFB framebuffer geometry {w}x{h}")
            # Reject late server reports for an unconfirmed/rolled-back geometry
            # while a restore SetDesktopSize to recovery_restore_target is active.
            self.over_budget_server_size = (w, h)
            self.recovery_active = True
            self.recovery_wait_guest_size = None
            self.recovery_offer_guest_size = None
            self.recovery_guest_deadline = 0.0
            self.recovery_fresh_mask = None
            self.recovery_present_rev = None
            self.desired_size = self.recovery_restore_target
            self.desired_seq = self.resize_seq
            if (
                self.inflight_resize is None
                and self.pending_resize is None
                and self.over_budget_retry_at <= 0.0
            ):
                self._schedule_over_budget_retry(time.monotonic())
            return False
        new_bytes = w * h * 4
        if not self._sync_fb_reservation(extra_bytes=new_bytes):
            if self.fb is None:
                raise ValueError(f"aggregate RFB framebuffer limit exceeded for {w}x{h}")
            # Delayed over-budget server growth on a live session: preserve the
            # affordable framebuffer, discard over-budget damage, and restore server size.
            print("UC3_RESIZE_OVER_BUDGET", self.channel_id, self.epoch, f"{w}x{h}", f"restore={self.fb_w}x{self.fb_h}", flush=True)
            self.over_budget_server_size = (w, h)
            self.recovery_active = True
            self.recovery_wait_guest_size = None
            self.recovery_offer_guest_size = None
            self.recovery_guest_deadline = 0.0
            self.recovery_fresh_mask = None
            self.recovery_present_rev = None
            self.over_budget_retry_delay = 1.0
            self.over_budget_retry_at = time.monotonic() + self.over_budget_retry_delay
            self.ambiguous_resize_bytes = 0
            self.ambiguous_resize_until = 0.0
            self.release_all()
            self.clip_copy_armed_until = 0.0
            self.clip_req_id = 0
            self.desired_size = (self.fb_w, self.fb_h)
            self.desired_seq = self.resize_seq
            self.pending_resize = (self.fb_w, self.fb_h, self.resize_seq)
            self.pending_resize_deadline = time.monotonic() + RESIZE_TIMEOUT_S
            self.dirty_full = True
            self.need_full_frame = True
            if (self.width, self.height) != (self.fb_w, self.fb_h):
                self.width, self.height = self.fb_w, self.fb_h
                self.send_uc3(pack_host_msg(UC3H_RESIZED, struct.pack(">HHH", self.fb_w, self.fb_h, 0)))
            return False
        self.over_budget_server_size = None
        self.over_budget_retry_at = 0.0
        self.over_budget_retry_delay = 0.0
        self.recovery_restore_target = None
        self.ambiguous_resize_bytes = 0
        self.ambiguous_resize_until = 0.0
        self.fb_bytes = new_bytes
        self.fb_w, self.fb_h = w, h
        self.fb = np.zeros((h, w, 4), dtype=np.uint8)
        self.dirty_rects.clear()
        self.dirty_full = True
        self.need_full_frame = True
        self.has_pixels = False
        self.pending_credit_rev = None
        self.recovery_present_rev = None
        if self.recovery_active or (w, h) != self.guest_size:
            self.recovery_active = True
            self.recovery_fresh_mask = np.zeros((h, w), dtype=bool)
            self.release_all()
            self.clip_copy_armed_until = 0.0
            self.clip_req_id = 0
        else:
            self.recovery_fresh_mask = None
        self._sync_fb_reservation()
        return True

    def _record_dirty(self, x: int, y: int, w: int, h: int) -> None:
        if self.dirty_full or w <= 0 or h <= 0:
            return
        self.dirty_rects.append((x, y, w, h))
        if len(self.dirty_rects) >= MAX_DIRTY_RECTS:
            self.dirty_full = True
            self.dirty_rects.clear()

    def _parse_server_msg(self) -> bool:
        if self._fbu_remaining is not None:
            return self._parse_fb_update()
        buf = self.rfb_buf
        if len(buf) < 1:
            return False
        msg_type = buf[0]
        if msg_type == RFB_S2C_FB_UPDATE:
            return self._parse_fb_update()
        if msg_type == RFB_S2C_SET_CMAP:
            if len(buf) < 6:
                return False
            _, _, _first_colour, count = struct.unpack_from(">BBHH", buf, 0)
            if count > 4096:
                raise ValueError(f"oversized RFB SetColourMapEntries count {count}")
            total = 6 + count * 6
            if len(buf) < total:
                return False
            del buf[:total]
            return True
        if msg_type == RFB_S2C_BELL:
            del buf[:1]
            return True
        if msg_type == RFB_S2C_SERVER_CUT_TEXT:
            if len(buf) < 8:
                return False
            length = struct.unpack_from(">I", buf, 4)[0]
            if length > 16 * 1024 * 1024:
                raise ValueError("oversized RFB ServerCutText")
            if len(buf) < 8 + length:
                return False
            text = bytes(buf[8 : 8 + length])
            del buf[: 8 + length]
            self._handle_server_cut_text(text)
            return True
        raise ValueError(f"unknown RFB server message type {msg_type}")

    def _parse_fb_update(self) -> bool:
        buf = self.rfb_buf
        if self.fb is None:
            raise ValueError("RFB update before ServerInit")
        if self._fbu_remaining is None:
            if len(buf) < 4:
                return False
            num_rects = struct.unpack_from(">H", buf, 2)[0]
            if num_rects > MAX_RFB_RECTS_PER_UPDATE:
                raise ValueError(f"excessive RFB rect count {num_rects}")
            del buf[:4]
            self._fbu_remaining = num_rects
            self._fbu_pixels_seen = 0
            self._fbu_resized = None
            self._fbu_pending_rect = None

        while self._fbu_remaining > 0:
            if len(buf) < 12:
                return False
            x, y, w, h, enc = struct.unpack_from(">HHHHi", buf, 0)
            if enc == RFB_ENC_LAST_RECT:
                del buf[:12]
                self._fbu_remaining = 0
                self._fbu_pending_rect = None
                break
            if enc == RFB_ENC_RAW:
                srv_w, srv_h = self.over_budget_server_size or (self.fb_w, self.fb_h)
                if x + w > srv_w or y + h > srv_h:
                    raise ValueError("RFB Raw rect out of bounds")
                pixels_in_rect = w * h
                if self._fbu_pixels_seen + pixels_in_rect > 4 * srv_w * srv_h:
                    raise ValueError("RFB Raw pixel area exceeds update limit")
                nbytes = pixels_in_rect * 4
                if len(buf) < 12 + nbytes:
                    self._fbu_pending_rect = (x, y, w, h, 12 + nbytes)
                    return False
                self._fbu_pending_rect = None
                if w > 0 and h > 0:
                    if self.over_budget_server_size is None:
                        arr = np.frombuffer(buf, dtype=np.uint8, count=nbytes, offset=12).reshape(h, w, 4)
                        self.fb[y : y + h, x : x + w] = arr
                        del arr
                        if self.recovery_fresh_mask is not None:
                            self.recovery_fresh_mask[y : y + h, x : x + w] = True
                            if bool(self.recovery_fresh_mask.all()):
                                self.recovery_fresh_mask = None
                                self.has_pixels = True
                                self.dirty_full = True
                                self.need_full_frame = False
                        else:
                            self.has_pixels = True
                            self._record_dirty(x, y, w, h)
                    self._fbu_pixels_seen += pixels_in_rect
                del buf[: 12 + nbytes]
                self._fbu_remaining -= 1
            elif enc == RFB_ENC_COPYRECT:
                if len(buf) < 16:
                    return False
                srv_w, srv_h = self.over_budget_server_size or (self.fb_w, self.fb_h)
                sx, sy = struct.unpack_from(">HH", buf, 12)
                if sx + w > srv_w or sy + h > srv_h or x + w > srv_w or y + h > srv_h:
                    raise ValueError("RFB CopyRect out of bounds")
                pixels_in_rect = w * h
                if self._fbu_pixels_seen + pixels_in_rect > 4 * srv_w * srv_h:
                    raise ValueError("RFB CopyRect pixel area exceeds update limit")
                if w > 0 and h > 0:
                    if self.over_budget_server_size is None:
                        src = self.fb[sy : sy + h, sx : sx + w]
                        if not (x + w <= sx or sx + w <= x or y + h <= sy or sy + h <= y):
                            src = src.copy()
                        self.fb[y : y + h, x : x + w] = src
                        if self.recovery_fresh_mask is not None:
                            src_mask = self.recovery_fresh_mask[sy : sy + h, sx : sx + w].copy()
                            self.recovery_fresh_mask[y : y + h, x : x + w] = src_mask
                            if bool(self.recovery_fresh_mask.all()):
                                self.recovery_fresh_mask = None
                                self.has_pixels = True
                                self.dirty_full = True
                                self.need_full_frame = False
                        else:
                            self.has_pixels = True
                            self._record_dirty(x, y, w, h)
                    self._fbu_pixels_seen += pixels_in_rect
                del buf[:16]
                self._fbu_remaining -= 1
            elif enc == RFB_ENC_DESKTOP_SIZE:
                if not (UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT):
                    raise ValueError(f"invalid DesktopSize {w}x{h}")
                del buf[:12]
                geom_changed = w != self.fb_w or h != self.fb_h or self.over_budget_server_size is not None
                if geom_changed or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)):
                    if (
                        self._init_fb(w, h)
                        and self.pending_resize is None
                        and ((w, h) != self.desired_size or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)))
                    ):
                        self.desired_size = (w, h)
                        self._fbu_resized = (w, h)
                self._fbu_remaining -= 1
            elif enc == RFB_ENC_EXTENDED_DESKTOP_SIZE:
                if len(buf) < 16:
                    return False
                n_screens = buf[12]
                total_len = 16 + n_screens * 16
                if len(buf) < total_len:
                    return False
                screens = []
                pos = 16
                for _ in range(n_screens):
                    sid, sx, sy, sw, sh, sflags = struct.unpack_from(">IHHHHI", buf, pos)
                    pos += 16
                    screens.append(ScreenInfo(sid, sx, sy, sw, sh, sflags))
                del buf[:total_len]
                if screens:
                    self.screens = screens
                    self.has_server_screens = True
                    if self.pending_resize is not None:
                        self.pending_resize_deadline = 0.0
                if x == 1:
                    prev_inflight = self.inflight_resize
                    self.inflight_resize = None
                    if y == 0:
                        if not (UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT):
                            raise ValueError(f"invalid ExtendedDesktopSize {w}x{h}")
                        accepted = True
                        if w != self.fb_w or h != self.fb_h or self.over_budget_server_size is not None:
                            accepted = self._init_fb(w, h)
                        if accepted:
                            if self.pending_resize is None and (w, h) != self.desired_size:
                                self.pending_resize = (self.desired_size[0], self.desired_size[1], self.desired_seq)
                                self.pending_resize_deadline = time.monotonic() + RESIZE_TIMEOUT_S
                            elif (
                                self.pending_resize is None
                                and (
                                    (w, h) != (self.width, self.height)
                                    or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h))
                                )
                            ):
                                self._fbu_resized = (w, h)
                    else:
                        print("UC3_RESIZE_REFUSED", self.channel_id, self.epoch, x, y, f"{w}x{h}", flush=True)
                        if prev_inflight is not None:
                            amb_bytes = prev_inflight[0] * prev_inflight[1] * 4
                            if amb_bytes > self.fb_bytes:
                                self.ambiguous_resize_bytes = max(self.ambiguous_resize_bytes, amb_bytes)
                                self.ambiguous_resize_until = time.monotonic() + RESIZE_TIMEOUT_S
                        if self.over_budget_server_size is not None:
                            self._schedule_over_budget_retry(time.monotonic())
                        self.dirty_full = True
                        self.need_full_frame = True
                        if (
                            self.pending_resize is None
                            and self.over_budget_server_size is None
                            and self.recovery_restore_target is None
                            and (
                                (self.fb_w, self.fb_h) != (self.width, self.height)
                                or (
                                    self.recovery_active
                                    and (self.fb_w, self.fb_h) != self.guest_size
                                    and self.recovery_wait_guest_size != (self.fb_w, self.fb_h)
                                )
                            )
                        ):
                            self.desired_size = (self.fb_w, self.fb_h)
                            self._fbu_resized = (self.fb_w, self.fb_h)
                else:
                    if x == 0:
                        if not (UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT):
                            raise ValueError(f"invalid ExtendedDesktopSize {w}x{h}")
                        geom_changed = w != self.fb_w or h != self.fb_h or self.over_budget_server_size is not None
                        if geom_changed or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)):
                            if (
                                self._init_fb(w, h)
                                and self.pending_resize is None
                                and ((w, h) != self.desired_size or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)))
                            ):
                                self.desired_size = (w, h)
                                self._fbu_resized = (w, h)
                    elif x == 2:
                        if UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT:
                            geom_changed = w != self.fb_w or h != self.fb_h or self.over_budget_server_size is not None
                            if geom_changed or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)):
                                if (
                                    self._init_fb(w, h)
                                    and self.pending_resize is None
                                    and ((w, h) != self.desired_size or ((w, h) != self.guest_size and self.recovery_wait_guest_size != (w, h)))
                                ):
                                    self.desired_size = (w, h)
                                    self._fbu_resized = (w, h)
                self._fbu_remaining -= 1
            else:
                raise ValueError(f"unsupported RFB encoding {enc}")

        self._fbu_remaining = None
        self._fbu_pending_rect = None
        self.rfb_update_in_flight = False
        if self.recovery_fresh_mask is not None and self.over_budget_server_size is None:
            self.need_full_frame = True
        resized = self._fbu_resized
        self._fbu_resized = None
        if resized is not None and self.pending_resize is None and self.inflight_resize is None:
            rw, rh = resized
            self.desired_size = (rw, rh)
            if (rw, rh) != (self.width, self.height) or (rw, rh) != self.guest_size:
                self._offer_guest_geometry(rw, rh)
        self._sync_fb_reservation()
        self._maybe_send_resize()
        self._maybe_emit_frame()
        self._maybe_request_update()
        return True

    def _schedule_over_budget_retry(self, now: float) -> None:
        base = self.over_budget_retry_delay if self.over_budget_retry_delay > 0.0 else 0.5
        self.over_budget_retry_delay = min(RESIZE_TIMEOUT_S * 2.0, max(1.0, base * 2.0))
        self.over_budget_retry_at = now + self.over_budget_retry_delay

    def _try_recover_over_budget(self, now: float) -> None:
        if (
            self.closed
            or self.rfb_stage != "running"
            or self._fbu_remaining is not None
            or self.over_budget_server_size is None
            or self.inflight_resize is not None
            or self.pending_resize is not None
        ):
            return
        sw, sh = self.over_budget_server_size
        if (
            (sw, sh) != self.recovery_guest_rejected_size
            and self._sync_fb_reservation(extra_bytes=sw * sh * 4)
            and self._init_fb(sw, sh)
        ):
            self.recovery_active = True
            self._offer_guest_geometry(sw, sh, now)
            if not self.paused:
                self.need_full_frame = False
                self.rfb_update_in_flight = True
                self.fb_requests_sent += 1
                self._emit_rfb(_rfb_fb_update_req(0, 0, 0, self.fb_w, self.fb_h))
            return
        if now < self.over_budget_retry_at:
            return
        self.pending_resize = (self.fb_w, self.fb_h, self.resize_seq)
        self.pending_resize_deadline = now + RESIZE_TIMEOUT_S
        self._schedule_over_budget_retry(now)
        self._maybe_send_resize(now)

    def _maybe_rollback_unconfirmed_recovery(self, now: float) -> None:
        if (
            self.closed
            or self.rfb_stage != "running"
            or self._fbu_remaining is not None
            or self.recovery_wait_guest_size is None
            or now < self.recovery_guest_deadline
        ):
            return
        rejected = self.recovery_wait_guest_size
        gw, gh = self.guest_size
        self.recovery_wait_guest_size = None
        self.recovery_offer_guest_size = None
        self.recovery_guest_deadline = 0.0
        self.recovery_guest_rejected_size = rejected
        self.recovery_present_rev = None
        if gw > 0 and gh > 0 and self._init_fb(gw, gh):
            self.over_budget_server_size = rejected
            self.recovery_restore_target = (gw, gh)
            self.recovery_active = True
            self.recovery_fresh_mask = None
            self.width, self.height = gw, gh
            self.desired_size = (gw, gh)
            self.desired_seq = self.resize_seq
            self.over_budget_retry_delay = 1.0
            self.over_budget_retry_at = now
            self.pending_resize = (gw, gh, self.resize_seq)
            self.pending_resize_deadline = now + RESIZE_TIMEOUT_S
            self.send_uc3(pack_host_msg(UC3H_RESIZED, struct.pack(">HHH", gw, gh, 0)))
            self._sync_fb_reservation()
            self._maybe_send_resize(now)

    def _maybe_send_resize(self, now: float | None = None) -> None:
        if (
            self.closed
            or self.rfb_stage != "running"
            or not self.has_server_screens
            or self.inflight_resize is not None
            or self.pending_resize is None
        ):
            return
        t = time.monotonic() if now is None else now
        w, h, seq = self.pending_resize
        self.pending_resize = None
        self.pending_resize_deadline = 0.0
        self.inflight_resize = (w, h, seq, t + RESIZE_TIMEOUT_S)
        self._emit_rfb(_rfb_set_desktop_size(w, h, self.screens))

    def check_timeouts(self, now: float) -> None:
        if self.closed or self.rfb_stage != "running":
            return
        self._maybe_rollback_unconfirmed_recovery(now)
        inflight_expired = self.inflight_resize is not None and now >= self.inflight_resize[3]
        pending_expired = (
            self.pending_resize is not None
            and not self.has_server_screens
            and self.pending_resize_deadline > 0.0
            and now >= self.pending_resize_deadline
        )
        if not (inflight_expired or pending_expired):
            if self.ambiguous_resize_until > 0.0 and now >= self.ambiguous_resize_until:
                self.ambiguous_resize_bytes = 0
                self.ambiguous_resize_until = 0.0
                self._sync_fb_reservation()
            if (
                self._fbu_remaining is None
                and self.recovery_active
                and self.over_budget_server_size is None
                and self.recovery_restore_target is None
                and self.inflight_resize is None
                and self.pending_resize is None
                and self.recovery_wait_guest_size is None
                and self.fb_w > 0
                and self.fb_h > 0
                and (self.fb_w, self.fb_h) != self.guest_size
            ):
                self._offer_guest_geometry(self.fb_w, self.fb_h, now)
            self._try_recover_over_budget(now)
            return
        if inflight_expired:
            iw, ih, _iseq, _idl = self.inflight_resize
            amb_bytes = iw * ih * 4
            if amb_bytes > self.fb_bytes:
                self.ambiguous_resize_bytes = max(self.ambiguous_resize_bytes, amb_bytes)
                self.ambiguous_resize_until = now + RESIZE_TIMEOUT_S
            self.inflight_resize = None
            if self.over_budget_server_size is not None:
                self._schedule_over_budget_retry(now)
        if pending_expired:
            self.pending_resize = None
            self.pending_resize_deadline = 0.0
        if (
            self._fbu_remaining is None
            and self.pending_resize is None
            and self.over_budget_server_size is None
            and self.recovery_restore_target is None
            and self.fb_w > 0
            and self.fb_h > 0
            and (
                (self.fb_w, self.fb_h) != (self.width, self.height)
                or (
                    self.recovery_active
                    and self.inflight_resize is None
                    and self.recovery_wait_guest_size is None
                    and (self.fb_w, self.fb_h) != self.guest_size
                )
            )
        ):
            self._offer_guest_geometry(self.fb_w, self.fb_h, now)
        self._try_recover_over_budget(now)
        self._sync_fb_reservation()
        self._maybe_send_resize(now)
        self._maybe_emit_frame()

    def _maybe_request_update(self) -> None:
        if (
            self.closed
            or self.rfb_stage != "running"
            or self.paused
            or self.rfb_update_in_flight
            or self.fb is None
            or (self.pending_credit_rev is not None and self.dirty_full)
        ):
            return
        incremental = 0 if self.need_full_frame else 1
        self.need_full_frame = False
        self.rfb_update_in_flight = True
        self.fb_requests_sent += 1
        self._emit_rfb(_rfb_fb_update_req(incremental, 0, 0, self.fb_w, self.fb_h))

    def _maybe_emit_frame(self) -> None:
        if (
            self.closed
            or self.paused
            or self._fbu_remaining is not None
            or self.over_budget_server_size is not None
            or self.recovery_wait_guest_size is not None
            or self.recovery_fresh_mask is not None
            or (
                self.recovery_active
                and ((self.fb_w, self.fb_h) != self.guest_size or self.pixel_depth != self.guest_depth)
            )
            or self.fb_w > self.guest_size[0]
            or self.fb_h > self.guest_size[1]
            or (self.fb_w * self.fb_h) > (self.guest_size[0] * self.guest_size[1])
            or self.pending_credit_rev is not None
            or self.fb is None
            or not self.has_pixels
            or (self.fb_w, self.fb_h) != (self.width, self.height)
        ):
            return
        if self.dirty_full:
            rects = [(0, 0, self.fb_w, self.fb_h)]
            flags = UC3H_FRAME_FULL
        else:
            rects = coalesce_rects(self.dirty_rects, self.fb_w, self.fb_h)
            flags = 0
        if not rects:
            return
        if self.pixel_depth == 16:
            flags |= UC3H_FRAME_DEPTH16

        self.dirty_rects.clear()
        self.dirty_full = False
        self.revision += 1
        rev = self.revision
        self.pending_credit_rev = rev
        self.pending_credit_seq = self.resize_seq
        if self.recovery_active:
            self.recovery_present_rev = rev

        payload = bytearray(
            struct.pack(">IHHHH", rev, self.fb_w, self.fb_h, flags, len(rects))
        )
        for x, y, w, h in rects:
            patch = self.fb[y : y + h, x : x + w]
            pixels = normalize_pixels(patch, self.pixel_depth)
            payload.extend(struct.pack(">HHHH", x, y, w, h))
            payload.extend(pixels)
        self.frames_emitted += 1
        self.frame_bytes_emitted += len(payload)
        if self.trace:
            print("TRACE_FRAME", self.channel_id, rev, f"{self.fb_w}x{self.fb_h}", len(rects), len(payload), flush=True)
        self.send_uc3(pack_host_msg(UC3H_FRAME, bytes(payload), flags=self.resize_seq))

    def _handle_server_cut_text(self, text: bytes) -> None:
        now = time.monotonic()
        if not self.focused or self._recovery_blocks_input() or now > self.clip_copy_armed_until:
            self.clip_copy_armed_until = 0.0
            self.clip_req_id = 0
            self.dropped_server_cut_count += 1
            print("UC3_CLIP_DROPPED", self.channel_id, self.epoch, self.dropped_server_cut_count, flush=True)
            return
        # Note: RFC 6143 ServerCutText carries no origin token; one-use req_id correlates our bridge hop.
        req_id = self.clip_req_id
        self.clip_copy_armed_until = 0.0
        self.clip_req_id = 0
        safe = _truncate_utf8(text, UC3_CLIP_MAX_BYTES)
        self.send_uc3(pack_host_msg(UC3H_CLIP_DATA, safe, flags=req_id))

    def _sync_modifiers(self, modifiers: int) -> None:
        desired: set[int] = set()
        if modifiers & (UC3_MOD_SHIFT | UC3_MOD_RIGHT_SHIFT):
            desired.add(XK_SHIFT_L)
        if modifiers & (UC3_MOD_CMD | UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL):
            desired.add(XK_CONTROL_L)
        if modifiers & (UC3_MOD_OPTION | UC3_MOD_RIGHT_OPTION):
            desired.add(XK_ALT_L)

        out = bytearray()
        for ks in sorted(self.held_mods - desired):
            out.extend(_rfb_key_event(False, ks))
        for ks in sorted(desired - self.held_mods):
            out.extend(_rfb_key_event(True, ks))
        self.held_mods = desired
        if out and self.rfb_stage == "running":
            self._emit_rfb(bytes(out))

    def release_all(self) -> None:
        """Emit RFB KeyUp for all held keys/modifiers and PointerUp for held buttons."""
        out = bytearray()
        for vkey in list(self.pressed_keys):
            ks = self.pressed_keys.pop(vkey)
            out.extend(_rfb_key_event(False, ks))
        for ks in sorted(self.held_mods):
            out.extend(_rfb_key_event(False, ks))
        self.held_mods.clear()
        if self.pointer_buttons:
            self.pointer_buttons = 0
            out.extend(_rfb_pointer_event(0, self.pointer_x, self.pointer_y))
        self.clip_copy_armed_until = 0.0
        if out and self.rfb_stage == "running":
            self.release_all_count += 1
            print("UC3_RELEASE_ALL", self.channel_id, self.epoch, self.release_all_count, flush=True)
            self._emit_rfb(bytes(out))

    def on_uc3_message(self, msg_type: int, flags: int, payload: bytes) -> None:
        if self.closed:
            return
        if msg_type == UC3H_PRESENT:
            if len(payload) != 4:
                raise ValueError("invalid UC3H_PRESENT")
            rev = struct.unpack_from(">I", payload, 0)[0]
            if self.trace:
                print("TRACE_PRESENT", self.channel_id, rev, "pending=", self.pending_credit_rev, flush=True)
            if self.pending_credit_rev is not None and rev == self.pending_credit_rev:
                self.pending_credit_rev = None
                if flags & UC3H_PRESENT_DROPPED:
                    self.recovery_present_rev = None
                    self.dirty_full = True
                    self.need_full_frame = True
                elif (
                    self.recovery_active
                    and rev == self.recovery_present_rev
                    and self.over_budget_server_size is None
                    and self.recovery_wait_guest_size is None
                    and self.recovery_fresh_mask is None
                    and (self.fb_w, self.fb_h) == self.guest_size
                    and self.pixel_depth == self.guest_depth
                ):
                    self.recovery_active = False
                    self.recovery_present_rev = None
                    self.recovery_guest_rejected_size = None
                self._maybe_emit_frame()
                self._maybe_request_update()
            return

        if msg_type == UC3H_REFRESH:
            if len(payload) != 0:
                raise ValueError("invalid UC3H_REFRESH")
            self.dirty_full = True
            self.need_full_frame = True
            self._maybe_emit_frame()
            self._maybe_request_update()
            return

        if msg_type == UC3H_PAUSE:
            if len(payload) != 1:
                raise ValueError("invalid UC3H_PAUSE")
            paused = payload[0] != 0
            if paused:
                self.clip_copy_armed_until = 0.0
                self.clip_req_id = 0
            if paused != self.paused:
                self.paused = paused
                self.pause_transitions += 1
                print("UC3_PAUSE", self.channel_id, self.epoch, int(paused), self.fb_requests_sent, flush=True)
                if not paused:
                    self._maybe_emit_frame()
                    self._maybe_request_update()
            return

        if msg_type == UC3H_FOCUS:
            if len(payload) != 1:
                raise ValueError("invalid UC3H_FOCUS")
            self.focused = payload[0] != 0
            if not self.focused:
                self.clip_copy_armed_until = 0.0
                self.clip_req_id = 0
                self.release_all()
            return

        if msg_type == UC3H_MENU:
            if len(payload) != 1:
                raise ValueError("invalid UC3H_MENU")
            if payload[0] != 0:
                self.clip_copy_armed_until = 0.0
                self.clip_req_id = 0
                self.release_all()
            return

        if msg_type == UC3H_RESIZE:
            if len(payload) != 6:
                raise ValueError("invalid UC3H_RESIZE")
            w, h, depth, _ = struct.unpack_from(">HHBB", payload, 0)
            if depth not in (16, 32):
                raise ValueError("invalid resize pixel_depth")
            if not (UC3_MIN_WIDTH <= w <= UC3_MAX_RFB_WIDTH and UC3_MIN_HEIGHT <= h <= UC3_MAX_RFB_HEIGHT):
                self._refuse_resize_recoverable("oob", w, h, flags, depth)
                return
            self.guest_size = (w, h)
            self.guest_depth = depth
            if self.recovery_wait_guest_size is not None:
                self.recovery_wait_guest_size = None
                self.recovery_offer_guest_size = None
                self.recovery_guest_deadline = 0.0
                self.recovery_guest_rejected_size = None
                self.recovery_present_rev = None
            if (w, h) != self.recovery_restore_target:
                self.recovery_restore_target = None
                self.recovery_guest_rejected_size = None
            if not self._sync_fb_reservation(extra_bytes=w * h * 4):
                self._refuse_resize_recoverable("budget", w, h, flags, depth)
                return
            if (w, h) != (self.fb_w, self.fb_h) and (w * h * 4) >= self.ambiguous_resize_bytes:
                self.ambiguous_resize_bytes = 0
                self.ambiguous_resize_until = 0.0
            self.resize_seq = flags
            self.desired_size = (w, h)
            self.desired_seq = flags
            if depth != self.pixel_depth:
                self.pixel_depth = depth
                self.dirty_full = True
            self.width, self.height = w, h
            if self.pending_credit_rev is not None and self.pending_credit_seq != self.resize_seq:
                self.pending_credit_rev = None
            if self.trace:
                print("TRACE_RESIZE", self.channel_id, f"{w}x{h}", self.resize_seq, flush=True)
            if (
                (w, h) == (self.fb_w, self.fb_h)
                and self.inflight_resize is None
                and self.over_budget_server_size is None
            ):
                self.pending_resize = None
                self.pending_resize_deadline = 0.0
                self.dirty_full = True
                self._maybe_emit_frame()
                self._maybe_request_update()
            else:
                self.pending_resize = (w, h, self.resize_seq)
                if self.rfb_stage == "running" and (not self.has_server_screens or self.inflight_resize is not None):
                    self.pending_resize_deadline = time.monotonic() + RESIZE_TIMEOUT_S
                self._maybe_send_resize()
            return

        if msg_type == UC3H_CLIP_ARM_COPY:
            if len(payload) != 0:
                raise ValueError("invalid UC3H_CLIP_ARM_COPY")
            if not self.focused or self._recovery_blocks_input():
                self.clip_copy_armed_until = 0.0
                self.clip_req_id = 0
                return
            self.clip_req_id = flags
            self.clip_copy_armed_until = time.monotonic() + 3.0
            return

        if msg_type == UC3H_CLIP_PUT:
            if len(payload) > UC3_CLIP_MAX_BYTES:
                raise ValueError("oversized UC3H_CLIP_PUT")
            if self.focused and self.rfb_stage == "running" and not self._recovery_blocks_input():
                self._emit_rfb(_rfb_client_cut_text(payload))
            return

        if msg_type == UC3H_INPUT:
            self._handle_input(payload)
            return

        if msg_type == UC3H_CLOSE:
            self.release_all()
            return

    def _handle_input(self, payload: bytes) -> None:
        if len(payload) < 2 or self.rfb_stage != "running":
            return
        kind, _ = payload[0], payload[1]
        if kind == UC3_INPUT_RELEASE_ALL:
            self.release_all()
            return
        if kind == UC3_INPUT_MENU:
            if len(payload) >= 3 and payload[2] != 0:
                self.release_all()
            return
        # Guard against blind edits while recovery has not displayed fresh confirmed pixels.
        if not self.focused or self._recovery_blocks_input():
            return
        if kind in (UC3_INPUT_KEY_DOWN, UC3_INPUT_KEY_UP):
            if len(payload) < 8:
                raise ValueError("truncated key input")
            vkey, _kflags, mods, _char, _rsv = struct.unpack_from(">BBHBB", payload, 2)
            self._sync_modifiers(mods)
            if kind == UC3_INPUT_KEY_DOWN:
                ks = self.pressed_keys.get(vkey)
                if ks is None:
                    ks = adb_to_keysym(vkey, mods)
                if ks is not None:
                    self.pressed_keys[vkey] = ks
                    self._emit_rfb(_rfb_key_event(True, ks))
            else:
                ks = self.pressed_keys.pop(vkey, None)
                if ks is None:
                    ks = adb_to_keysym(vkey, mods)
                if ks is not None:
                    self._emit_rfb(_rfb_key_event(False, ks))
        elif kind == UC3_INPUT_MODIFIERS:
            if len(payload) < 4:
                raise ValueError("truncated modifiers input")
            (mods,) = struct.unpack_from(">H", payload, 2)
            self._sync_modifiers(mods)
        elif kind in (UC3_INPUT_POINTER_MOVE, UC3_INPUT_POINTER_BUTTON):
            if len(payload) < 8:
                raise ValueError("truncated pointer input")
            x, y, btns, _ = struct.unpack_from(">HHBB", payload, 2)
            self.pointer_x = min(max(0, x), max(0, self.fb_w - 1))
            self.pointer_y = min(max(0, y), max(0, self.fb_h - 1))
            self.pointer_buttons = mac_buttons_to_rfb(btns)
            self._emit_rfb(_rfb_pointer_event(self.pointer_buttons, self.pointer_x, self.pointer_y))
        elif kind == UC3_INPUT_POINTER_WHEEL:
            if len(payload) < 10:
                raise ValueError("truncated wheel input")
            x, y, dx, dy = struct.unpack_from(">HHhh", payload, 2)
            self.pointer_x = min(max(0, x), max(0, self.fb_w - 1))
            self.pointer_y = min(max(0, y), max(0, self.fb_h - 1))
            out = bytearray()
            for delta, pos_bit, neg_bit in ((dy, 1 << 3, 1 << 4), (dx, 1 << 6, 1 << 5)):
                if delta:
                    bit = pos_bit if delta > 0 else neg_bit
                    steps = min(abs(delta), 16)
                    for _ in range(steps):
                        out.extend(_rfb_pointer_event(self.pointer_buttons | bit, self.pointer_x, self.pointer_y))
                        out.extend(_rfb_pointer_event(self.pointer_buttons, self.pointer_x, self.pointer_y))
            if out:
                self._emit_rfb(bytes(out))


@dataclass
class _ClientConn:
    sock: socket.socket
    created_at: float = field(default_factory=time.monotonic)
    in_buf: bytearray = field(default_factory=bytearray)
    out_buf: bytearray = field(default_factory=bytearray)
    out_pkt_sizes: deque = field(default_factory=deque)
    mid_packet_tx: bool = False
    channel_id: int | None = None
    epoch: int = 0
    rfb: RfbSession | None = None
    closing_on_flush: bool = False
    closing_since: float = 0.0


class MuxRelay:
    """Multiplexes multiple `uc3` Unix clients over one framed `uc.mux` port."""

    def __init__(
        self,
        mux_port: socket.socket,
        listeners: list[socket.socket],
        manifest=MUX_MANIFEST,
        *,
        menu=None,
        cancel=None,
        mac=None,
        linux=None,
    ):
        self.mux_port = mux_port
        self.listeners = listeners
        self.manifest = manifest
        self.menu = menu
        self.cancel = cancel
        self.mac = mac
        self.linux = linux

        self.sel = None
        self.mux_in = bytearray()
        self.mux_out = bytearray()
        self.next_epoch = 0
        self.active_channels: dict[int, _ClientConn] = {}
        self.closing_channels: dict[int, tuple[int, float]] = {}  # channel_id -> (epoch, deadline)
        self.quarantined_channels: set[int] = set()
        self.clients: dict[int, _ClientConn] = {}  # fd -> _ClientConn
        self.total_out_bytes: int = 0
        self.total_fb_bytes: int = 0
        self.fatal_error: BaseException | None = None
        self.hello_info: tuple[int, int, str] | None = None
        self.last_activity = time.monotonic()

    def wait_hello(self, timeout: float = 10.0) -> tuple[int, int, str]:
        self.mux_port.setblocking(False)
        sel = selectors.DefaultSelector()
        sel.register(self.mux_port, selectors.EVENT_READ, data="mux")
        deadline = time.monotonic() + timeout
        try:
            while self.hello_info is None:
                if self.cancel is not None and self.cancel.signum:
                    raise InterruptedError("cancelled waiting for UC3_MUX_HELLO")
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("timed out waiting for UC3_MUX_HELLO")
                for _key, _mask in sel.select(timeout=min(0.2, remaining)):
                    self._on_mux_read()
            return self.hello_info
        finally:
            sel.close()

    def _alloc_channel(self) -> int | None:
        for ch in range(1, UC3_MAX_SESSIONS + 1):
            if (
                ch not in self.active_channels
                and ch not in self.closing_channels
                and ch not in self.quarantined_channels
            ):
                return ch
        return None

    def _reserve_fb_bytes(self, old_bytes: int, new_bytes: int) -> bool:
        delta = new_bytes - old_bytes
        if delta > 0 and self.total_fb_bytes + delta > MAX_AGGREGATE_FB_BYTES:
            return False
        self.total_fb_bytes = max(0, self.total_fb_bytes + delta)
        return True

    def _bump_epoch(self) -> int:
        self.next_epoch += 1
        return self.next_epoch

    def _queue_mux(self, ch: int, epoch: int, flags: int, payload: bytes = b"") -> None:
        frame = pack_mux_frame(ch, epoch, flags, payload)
        if len(self.mux_out) + len(frame) > MAX_MUX_OUT_BYTES:
            raise ValueError("uc.mux outbound buffer overflow")
        self.mux_out.extend(frame)

    def _clear_client_out(self, conn: _ClientConn) -> None:
        if conn.out_buf:
            self.total_out_bytes = max(0, self.total_out_bytes - len(conn.out_buf))
            conn.out_buf.clear()
        conn.out_pkt_sizes.clear()
        conn.mid_packet_tx = False

    def _queue_uc3(self, conn: _ClientConn, data: bytes) -> None:
        if conn.closing_on_flush or not data:
            return
        if (
            len(conn.out_buf) + len(data) > MAX_CLIENT_OUT_BYTES
            or self.total_out_bytes + len(data) > MAX_TOTAL_OUT_BYTES
        ):
            if conn.mid_packet_tx:
                # Never truncate a half-written packet and inject CLOSED mid-stream; close EOF cleanly.
                self._retire_client(conn, send_mux_close=True, closed_reason=None)
            else:
                self._clear_client_out(conn)
                self._retire_client(conn, send_mux_close=True, closed_reason=3)
            return
        conn.out_buf.extend(data)
        conn.out_pkt_sizes.append([len(data), len(data)])
        self.total_out_bytes += len(data)

    def _retire_client(self, conn: _ClientConn, *, send_mux_close: bool, closed_reason: int | None = None) -> None:
        fd = conn.sock.fileno()
        if conn.channel_id is not None and self.active_channels.get(conn.channel_id) is conn:
            del self.active_channels[conn.channel_id]
            if send_mux_close:
                self.closing_channels[conn.channel_id] = (conn.epoch, time.monotonic() + RESET_ACK_TIMEOUT_S)
                self._queue_mux(conn.channel_id, conn.epoch, UC3_MUX_CLOSE)
        if conn.rfb is not None:
            if (
                conn.rfb._fbu_remaining is not None
                or conn.rfb._fbu_pending_rect is not None
                or len(conn.rfb.rfb_buf) > 0
            ):
                if conn.rfb._fbu_pending_rect is not None:
                    rx, ry, rw, rh, need_total = conn.rfb._fbu_pending_rect
                    rect_desc = f"{rx},{ry},{rw},{rh}"
                    bytes_rem = max(0, need_total - len(conn.rfb.rfb_buf))
                else:
                    rect_desc = "none"
                    bytes_rem = len(conn.rfb.rfb_buf)
                print(
                    "UC3_MIDFRAME_TEARDOWN",
                    conn.rfb.channel_id,
                    conn.rfb.epoch,
                    f"fbu_remaining={conn.rfb._fbu_remaining}",
                    f"pending_rect={rect_desc}",
                    f"bytes_remaining={bytes_rem}",
                    f"rfb_buf_bytes={len(conn.rfb.rfb_buf)}",
                    f"reason={closed_reason}",
                    flush=True,
                )
            print(
                "UC3_STATS",
                conn.rfb.channel_id,
                conn.rfb.epoch,
                conn.rfb.app_id,
                conn.rfb.frames_emitted,
                conn.rfb.frame_bytes_emitted,
                conn.rfb.fb_requests_sent,
                conn.rfb.dropped_server_cut_count,
                conn.rfb.release_all_count,
                conn.rfb.pause_transitions,
                flush=True,
            )
            conn.rfb.release_resources()
        if self.menu is not None and conn.channel_id is not None:
            self.menu.finish(("uc3", conn.channel_id, conn.epoch), time.monotonic())
        if closed_reason is not None and fd >= 0 and not conn.closing_on_flush:
            if conn.rfb is not None:
                print("UC3_CLOSED", conn.rfb.channel_id, conn.rfb.epoch, closed_reason, flush=True)
            pkt = pack_host_msg(UC3H_CLOSED, struct.pack(">I", closed_reason))
            if (
                len(conn.out_buf) + len(pkt) <= MAX_CLIENT_OUT_BYTES + len(pkt)
                and self.total_out_bytes + len(pkt) <= MAX_TOTAL_OUT_BYTES + len(pkt)
            ):
                conn.out_buf.extend(pkt)
                conn.out_pkt_sizes.append([len(pkt), len(pkt)])
                self.total_out_bytes += len(pkt)
                conn.closing_on_flush = True
                conn.closing_since = time.monotonic()
                return
        self._drop_client(conn)

    def _drop_client(self, conn: _ClientConn) -> None:
        fd = conn.sock.fileno()
        self.clients.pop(fd, None)
        self._clear_client_out(conn)
        conn.in_buf.clear()
        if self.sel is not None:
            try:
                self.sel.unregister(conn.sock)
            except (KeyError, ValueError):
                pass
        try:
            conn.sock.close()
        except OSError:
            pass

    def _on_uc3_read(self, conn: _ClientConn) -> None:
        if conn.closing_on_flush:
            return
        try:
            chunk = conn.sock.recv(65536)
        except BlockingIOError:
            return
        except OSError:
            self._retire_client(conn, send_mux_close=True)
            return
        if not chunk:
            self._retire_client(conn, send_mux_close=True)
            return
        self.last_activity = time.monotonic()
        conn.in_buf.extend(chunk)
        try:
            while len(conn.in_buf) >= UC3_HOST_HDR_LEN:
                msg_type, flags, length = struct.unpack_from(">HHI", conn.in_buf, 0)
                if conn.channel_id is None:
                    if msg_type != UC3H_OPEN or length > 14 + UC3_MAX_APP_ID_LEN:
                        raise ValueError("expected bounded UC3H_OPEN before Open")
                else:
                    max_len = UC3H_MSG_MAX_LEN.get(msg_type)
                    if max_len is None or length > max_len:
                        raise ValueError(f"invalid or oversized uc3 msg {msg_type}: {length}")
                if len(conn.in_buf) < UC3_HOST_HDR_LEN + length:
                    break
                payload = bytes(conn.in_buf[UC3_HOST_HDR_LEN : UC3_HOST_HDR_LEN + length])
                del conn.in_buf[: UC3_HOST_HDR_LEN + length]
                self._handle_uc3_frame(conn, msg_type, flags, payload)
                if conn.closing_on_flush:
                    return
            if len(conn.in_buf) > MAX_CLIENT_IN_BYTES:
                raise ValueError("uc3 client inbound buffer overflow")
        except Exception:
            self._retire_client(conn, send_mux_close=True, closed_reason=1)

    def _handle_uc3_frame(self, conn: _ClientConn, msg_type: int, flags: int, payload: bytes) -> None:
        if conn.channel_id is None:
            if msg_type != UC3H_OPEN or len(payload) < 15:
                raise ValueError("expected UC3H_OPEN")
            session_id, generation, width, height, depth, app_len = struct.unpack_from(">IIHHBB", payload, 0)
            if (
                not 1 <= app_len <= UC3_MAX_APP_ID_LEN
                or len(payload) != 14 + app_len
                or not (UC3_MIN_WIDTH <= width <= UC3_MAX_RFB_WIDTH)
                or not (UC3_MIN_HEIGHT <= height <= UC3_MAX_RFB_HEIGHT)
                or depth not in (16, 32)
            ):
                raise ValueError("invalid UC3H_OPEN arguments")
            app_id = payload[14:].decode("ascii")
            if not APP_ID_RE.fullmatch(app_id) or app_id not in self.manifest:
                raise ValueError(f"unapproved app_id {app_id!r}")
            ch = self._alloc_channel()
            if ch is None:
                raise ValueError("no free mux channels")
            epoch = self._bump_epoch()
            conn.channel_id = ch
            conn.epoch = epoch
            conn.rfb = RfbSession(
                channel_id=ch,
                epoch=epoch,
                session_id=session_id,
                generation=generation,
                app_id=app_id,
                width=width,
                height=height,
                pixel_depth=depth,
                send_mux=self._queue_mux,
                send_uc3=lambda data, c=conn: self._queue_uc3(c, data),
                reserve_fb=self._reserve_fb_bytes,
            )
            self.active_channels[ch] = conn
            open_payload = app_id.encode("ascii") + b"\x00" + f"{width}x{height}".encode("ascii")
            self._queue_mux(ch, epoch, UC3_MUX_OPEN, open_payload)
            print("UC3_OPEN", ch, epoch, app_id, f"{width}x{height}", flush=True)
            return

        if self.menu is not None:
            now = time.monotonic()
            if msg_type == UC3H_MENU and len(payload) == 1:
                if payload[0]:
                    self.menu.begin(("uc3", conn.channel_id, conn.epoch), now)
                else:
                    self.menu.finish(("uc3", conn.channel_id, conn.epoch), now)
            elif msg_type == UC3H_FOCUS and len(payload) == 1 and payload[0] == 0:
                self.menu.finish(("uc3", conn.channel_id, conn.epoch), now)

        if conn.rfb is not None:
            conn.rfb.on_uc3_message(msg_type, flags, payload)
        if msg_type == UC3H_CLOSE:
            self._retire_client(conn, send_mux_close=True)

    def _on_mux_read(self) -> None:
        try:
            chunk = self.mux_port.recv(65536)
        except BlockingIOError:
            return
        if not chunk:
            raise EOFError("uc.mux port closed")
        self.mux_in.extend(chunk)
        while len(self.mux_in) >= UC3_MUX_HDR_LEN:
            ch, epoch, flags, length = struct.unpack_from(">HIHI", self.mux_in, 0)
            if length > UC3_MUX_MAX_PAYLOAD:
                raise ValueError("oversized uc.mux payload")
            if len(self.mux_in) < UC3_MUX_HDR_LEN + length:
                return
            payload = bytes(self.mux_in[UC3_MUX_HDR_LEN : UC3_MUX_HDR_LEN + length])
            del self.mux_in[: UC3_MUX_HDR_LEN + length]
            self._handle_mux_frame(ch, epoch, flags, payload)

    def _handle_mux_frame(self, ch: int, epoch: int, flags: int, payload: bytes) -> None:
        if ch == 0:
            if flags & UC3_MUX_HELLO:
                m = re.fullmatch(rb"([0-9]+) ([1-9][0-9]*) ([a-f0-9-]{36})", payload)
                if not m:
                    raise ValueError(f"bad UC3_MUX_HELLO: {payload!r}")
                self.hello_info = (int(m[1]), int(m[2]), m[3].decode("ascii"))
                print("MUX_HELLO", *self.hello_info, flush=True)
            return

        if flags & UC3_MUX_RESET_ACK:
            pending = self.closing_channels.get(ch)
            conn = self.active_channels.get(ch)
            matches_pending = pending is not None and pending[0] == epoch
            matches_active = conn is not None and conn.epoch == epoch
            if not matches_pending and not matches_active:
                # Ignore stale RESET_ACK / QUARANTINED from unrelated epochs.
                return
            if flags & UC3_MUX_ERROR:
                print("UC3_ERROR", ch, epoch, payload.decode("utf-8", "replace"), flush=True)
            if flags & UC3_MUX_QUARANTINED:
                self.quarantined_channels.add(ch)
            if matches_pending:
                del self.closing_channels[ch]
            if matches_active:
                self._retire_client(
                    conn,
                    send_mux_close=False,
                    closed_reason=UC3_CLOSE_ERROR if (flags & UC3_MUX_ERROR) else UC3_CLOSE_APP_FAILED,
                )
            return

        conn = self.active_channels.get(ch)
        if conn is None or conn.epoch != epoch:
            # Drop stale pre-epoch bytes cleanly!
            return

        if flags & UC3_MUX_READY:
            print("UC3_READY", ch, epoch, payload.decode("ascii", "replace"), flush=True)
            conn.rfb.on_mux_ready()
        if flags & UC3_MUX_DATA:
            try:
                conn.rfb.on_mux_data(payload)
            except Exception as exc:
                print("UC3_RFB_ERR", ch, epoch, type(exc).__name__, str(exc)[:100], flush=True)
                self._retire_client(conn, send_mux_close=True, closed_reason=UC3_CLOSE_APP_FAILED)
                return
        if flags & (UC3_MUX_CLOSE | UC3_MUX_ERROR):
            if flags & UC3_MUX_ERROR:
                print("UC3_ERROR", ch, epoch, payload.decode("utf-8", "replace"), flush=True)
                reason = UC3_CLOSE_ERROR
            elif len(payload) == 4:
                (raw_reason,) = struct.unpack_from(">I", payload, 0)
                reason = raw_reason if raw_reason in (0, 1, 2, 3) else UC3_CLOSE_APP_FAILED
            else:
                reason = UC3_CLOSE_APP_FAILED
            if flags & UC3_MUX_QUARANTINED:
                self.quarantined_channels.add(ch)
            else:
                self.closing_channels[ch] = (epoch, time.monotonic() + RESET_ACK_TIMEOUT_S)
            self._retire_client(conn, send_mux_close=False, closed_reason=reason)

    def _flush_writes(self) -> None:
        if self.mux_out:
            try:
                sent = self.mux_port.send(self.mux_out)
                del self.mux_out[:sent]
            except BlockingIOError:
                pass
        for conn in list(self.clients.values()):
            if conn.out_buf:
                try:
                    sent = conn.sock.send(conn.out_buf)
                    if sent > 0:
                        del conn.out_buf[:sent]
                        self.total_out_bytes = max(0, self.total_out_bytes - sent)
                        rem = sent
                        while conn.out_pkt_sizes and rem > 0:
                            head = conn.out_pkt_sizes[0]
                            if rem >= head[0]:
                                rem -= head[0]
                                conn.out_pkt_sizes.popleft()
                            else:
                                head[0] -= rem
                                rem = 0
                        conn.mid_packet_tx = bool(
                            conn.out_pkt_sizes and conn.out_pkt_sizes[0][0] < conn.out_pkt_sizes[0][1]
                        )
                except BlockingIOError:
                    pass
                except OSError:
                    self._retire_client(conn, send_mux_close=True)
                    continue
            if conn.closing_on_flush and not conn.out_buf:
                self._drop_client(conn)

    def _check_deadlines(self, now: float) -> None:
        for ch, (_ep, deadline) in list(self.closing_channels.items()):
            if now >= deadline:
                del self.closing_channels[ch]
                self.quarantined_channels.add(ch)
        for conn in list(self.clients.values()):
            if conn.closing_on_flush:
                if now - conn.closing_since >= CLOSE_DRAIN_TIMEOUT_S:
                    self._drop_client(conn)
            elif conn.channel_id is None:
                if now - conn.created_at >= PRE_OPEN_TIMEOUT_S:
                    self._drop_client(conn)
            elif conn.rfb is not None:
                conn.rfb.check_timeouts(now)

    def _close_listeners(self) -> None:
        for ln in self.listeners:
            if self.sel is not None:
                try:
                    self.sel.unregister(ln)
                except (KeyError, ValueError):
                    pass
            try:
                ln.close()
            except OSError:
                pass

    def serve(self, stop: threading.Event) -> None:
        self.sel = selectors.DefaultSelector()
        self.mux_port.setblocking(False)
        self.sel.register(self.mux_port, selectors.EVENT_READ, data="mux")
        for idx, ln in enumerate(self.listeners):
            ln.setblocking(False)
            self.sel.register(ln, selectors.EVENT_READ, data=("accept", idx))
        try:
            while not stop.is_set():
                if self.cancel is not None and self.cancel.signum:
                    break
                if self.mac is not None and self.mac.poll() is not None:
                    break
                if self.linux is not None and self.linux.poll() is not None:
                    break
                mux_events = selectors.EVENT_READ | (selectors.EVENT_WRITE if self.mux_out else 0)
                self.sel.modify(self.mux_port, mux_events, data="mux")
                for conn in list(self.clients.values()):
                    if conn.closing_on_flush:
                        ev = selectors.EVENT_WRITE if conn.out_buf else 0
                    else:
                        ev = selectors.EVENT_READ | (selectors.EVENT_WRITE if conn.out_buf else 0)
                    try:
                        if ev:
                            self.sel.modify(conn.sock, ev, data=conn)
                        else:
                            self._drop_client(conn)
                    except (KeyError, ValueError):
                        pass
                for key, mask in self.sel.select(timeout=0.1):
                    if key.data == "mux":
                        try:
                            if mask & selectors.EVENT_READ:
                                self._on_mux_read()
                            if mask & selectors.EVENT_WRITE:
                                self._flush_writes()
                        except Exception as exc:
                            self.fatal_error = exc
                            print("UC3_MUX_FATAL", type(exc).__name__, str(exc)[:120], flush=True)
                            self._close_listeners()
                            for conn in list(self.active_channels.values()):
                                self._retire_client(conn, send_mux_close=False, closed_reason=1)
                            deadline = time.monotonic() + 0.5
                            while self.clients and time.monotonic() < deadline:
                                try:
                                    self._flush_writes()
                                except OSError:
                                    break
                                if not self.clients:
                                    break
                                time.sleep(0.01)
                            return
                    elif isinstance(key.data, tuple) and key.data[0] == "accept":
                        try:
                            peer, _ = key.fileobj.accept()
                        except BlockingIOError:
                            continue
                        if len(self.clients) >= MAX_CLIENTS:
                            try:
                                peer.close()
                            except OSError:
                                pass
                            continue
                        peer.setblocking(False)
                        for opt in (socket.SO_SNDBUF, socket.SO_RCVBUF):
                            try:
                                peer.setsockopt(socket.SOL_SOCKET, opt, 4 * 1024 * 1024)
                            except OSError:
                                pass
                        conn = _ClientConn(sock=peer)
                        self.clients[peer.fileno()] = conn
                        self.sel.register(peer, selectors.EVENT_READ, data=conn)
                    elif isinstance(key.data, _ClientConn):
                        conn = key.data
                        if (mask & selectors.EVENT_READ) and not conn.closing_on_flush:
                            self._on_uc3_read(conn)
                        if (mask & selectors.EVENT_WRITE) and conn.sock.fileno() >= 0:
                            self._flush_writes()
                self._check_deadlines(time.monotonic())
                try:
                    self._flush_writes()
                except Exception as exc:
                    self.fatal_error = exc
                    print("UC3_MUX_FATAL", type(exc).__name__, str(exc)[:120], flush=True)
                    self._close_listeners()
                    for conn in list(self.active_channels.values()):
                        self._retire_client(conn, send_mux_close=False, closed_reason=1)
                    return
        finally:
            self._close_listeners()
            for conn in list(self.clients.values()):
                self._drop_client(conn)
            self.sel.close()
            self.sel = None
