"""Read-only SHM console frame client and VNC-compatible ``RpcConsole`` surface.

Implements the receiver half of ``RPC_METHOD_CONSOLE_FRAME = 46`` matching
``SheepShaver/src/include/console_frame.h`` and
``SheepStation/core/src/console_frame_shm.c``:

- Private ``0700`` temp dir and ``0600`` ``AF_UNIX`` listener socket.
- Peer EUID + PID verification (Darwin ``getpeereid`` + ``LOCAL_PEERPID``;
  Linux ``SO_PEERCRED``).
- ``recvmsg`` reading the 64-byte ``<8Q`` header and a single ``SCM_RIGHTS``
  read-only SHM/file descriptor (closing extra FDs and guaranteeing FD,
  mmap, and socket cleanup on all error paths).
- ``fstat`` UID, file-type, and exact/Darwin-page-rounded size checks,
  ``mmap(PROT_READ)`` BGRA8 -> RGB ``PIL.Image`` PNG export, and FNV-1a 64-bit
  hash parity with ``sse2e.vnc.frame_rgb_fnv1a64``.
- Never imports or initializes Twisted / ``vncdotool``.
"""
from __future__ import annotations

import array
import ctypes
import ctypes.util
import errno
import fcntl
import mmap
import os
import socket
import stat
import struct
import sys
import tempfile
import time
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any


from ._rpc_schema import (
    CONSOLE_FRAME_HEADER_SIZE,
    CONSOLE_FRAME_HEADER_STRUCT,
    CONSOLE_FRAME_MAX_BYTES,
    CONSOLE_FRAME_MAX_DIMENSION,
    CONSOLE_FRAME_MAX_PIXELS,
    CONSOLE_FRAME_VERSION,
)

# Verified against Darwin <sys/un.h>: SOL_LOCAL = 0, LOCAL_PEERPID = 2 (0x002).
DARWIN_SOL_LOCAL = 0
DARWIN_LOCAL_PEERPID = 2
LINUX_SO_PEERCRED = getattr(socket, "SO_PEERCRED", 17)
_UCRED_STRUCT = struct.Struct("iII")  # Linux struct ucred: pid_t, uid_t, gid_t

_LIBC_GETPEEREID: Any = None


class ConsoleFrameError(RuntimeError):
    """SHM console frame handshake, credential, header, or mapping error."""


class ConsoleSenderGoneError(ConsoleFrameError):
    """The sender hung up before its credentials could be read, so its frame is unusable."""


class StaleConsoleSessionError(ConsoleFrameError):
    """Console handle or binding is stale after restart, resize, exit, or mismatch."""

    def __init__(
        self,
        message: str,
        *,
        reason: str,
        expected: Any = None,
        observed: Any = None,
    ) -> None:
        self.reason = reason
        self.expected = expected
        self.observed = observed
        super().__init__(message)


class HeldMenuCleanupError(RuntimeError):
    """The held-menu button may remain down after failed cancellation."""


MENU_DRAG_MAX_STEPS = 20
DEFAULT_POINTER_TOLERANCE_PX = 8

# Raw Apple Extended Keyboard II ADB key codes matching shared/SDL/video_sdl3.cpp
# event2keycode() and shared/include/adb_keycodes.h.
_MODIFIER_KEYCODES: dict[str, int] = {
    "shift": 0x38,
    "lshift": 0x38,
    "shift_l": 0x38,
    "rshift": 0x7B,
    "shift_r": 0x7B,
    "ctrl": 0x36,
    "control": 0x36,
    "lctrl": 0x36,
    "control_l": 0x36,
    "rctrl": 0x7D,
    "control_r": 0x7D,
    "alt": 0x3A,
    "option": 0x3A,
    "opt": 0x3A,
    "lalt": 0x3A,
    "alt_l": 0x3A,
    "lopt": 0x3A,
    "loption": 0x3A,
    "ralt": 0x7C,
    "alt_r": 0x7C,
    "ropt": 0x7C,
    "roption": 0x7C,
    "super": 0x37,
    "meta": 0x37,
    "cmd": 0x37,
    "command": 0x37,
    "lsuper": 0x37,
    "lmeta": 0x37,
    "lcmd": 0x37,
    "super_l": 0x37,
    "meta_l": 0x37,
    "rsuper": 0x37,
    "rmeta": 0x37,
    "rcmd": 0x37,
    "super_r": 0x37,
    "meta_r": 0x37,
    "capslock": 0x39,
    "caps_lock": 0x39,
    "caps": 0x39,
}

_SHIFT_MODIFIER_CODES = frozenset({0x38, 0x7B})

_UNSHIFTED_CHAR_KEYCODES: dict[str, int] = {
    "a": 0x00,
    "b": 0x0B,
    "c": 0x08,
    "d": 0x02,
    "e": 0x0E,
    "f": 0x03,
    "g": 0x05,
    "h": 0x04,
    "i": 0x22,
    "j": 0x26,
    "k": 0x28,
    "l": 0x25,
    "m": 0x2E,
    "n": 0x2D,
    "o": 0x1F,
    "p": 0x23,
    "q": 0x0C,
    "r": 0x0F,
    "s": 0x01,
    "t": 0x11,
    "u": 0x20,
    "v": 0x09,
    "w": 0x0D,
    "x": 0x07,
    "y": 0x10,
    "z": 0x06,
    "1": 0x12,
    "2": 0x13,
    "3": 0x14,
    "4": 0x15,
    "5": 0x17,
    "6": 0x16,
    "7": 0x1A,
    "8": 0x1C,
    "9": 0x19,
    "0": 0x1D,
    "`": 0x32,
    "-": 0x1B,
    "=": 0x18,
    "[": 0x21,
    "]": 0x1E,
    "\\": 0x2A,
    ";": 0x29,
    "'": 0x27,
    ",": 0x2B,
    ".": 0x2F,
    "/": 0x2C,
    " ": 0x31,
    "\n": 0x24,
    "\r": 0x24,
    "\t": 0x30,
}

# Keep layout knowledge independent of Mac keycodes and vncdotool chord syntax.
# Each shifted glyph names its physical base key and X11 keysym spelling.
SHIFTED_PUNCTUATION = {
    "~": ("`", "asciitilde"),
    "!": ("1", "exclam"),
    "@": ("2", "at"),
    "#": ("3", "numbersign"),
    "$": ("4", "dollar"),
    "%": ("5", "percent"),
    "^": ("6", "asciicircum"),
    "&": ("7", "ampersand"),
    "*": ("8", "asterisk"),
    "(": ("9", "parenleft"),
    ")": ("0", "parenright"),
    "_": ("-", "underscore"),
    "+": ("=", "plus"),
    "{": ("[", "braceleft"),
    "}": ("]", "braceright"),
    "|": ("\\", "bar"),
    ":": (";", "colon"),
    '"': ("'", "quotedbl"),
    "<": (",", "less"),
    ">": (".", "greater"),
    "?": ("/", "question"),
}

_SHIFTED_CHAR_KEYCODES: dict[str, int] = {
    **{ch.upper(): code for ch, code in _UNSHIFTED_CHAR_KEYCODES.items() if "a" <= ch <= "z"},
    **{glyph: _UNSHIFTED_CHAR_KEYCODES[base]
       for glyph, (base, _) in SHIFTED_PUNCTUATION.items()},
}

_NAMED_KEYCODES: dict[str, int] = {
    **_MODIFIER_KEYCODES,
    "return": 0x24,
    "enter": 0x24,
    "tab": 0x30,
    "space": 0x31,
    "bsp": 0x33,
    "backspace": 0x33,
    "delete": 0x75,
    "del": 0x75,
    "forwarddelete": 0x75,
    "insert": 0x72,
    "ins": 0x72,
    "help": 0x72,
    "home": 0x73,
    "end": 0x77,
    "pgup": 0x74,
    "pageup": 0x74,
    "page_up": 0x74,
    "pgdn": 0x79,
    "pagedown": 0x79,
    "page_down": 0x79,
    "pgdown": 0x79,
    "esc": 0x35,
    "escape": 0x35,
    "up": 0x3E,
    "down": 0x3D,
    "left": 0x3B,
    "right": 0x3C,
    "numlock": 0x47,
    "num_lock": 0x47,
    "clear": 0x47,
    "f1": 0x7A,
    "f2": 0x78,
    "f3": 0x63,
    "f4": 0x76,
    "f5": 0x60,
    "f6": 0x61,
    "f7": 0x62,
    "f8": 0x64,
    "f9": 0x65,
    "f10": 0x6D,
    "f11": 0x67,
    "f12": 0x6F,
    "f13": 0x69,
    "printscreen": 0x69,
    "print_screen": 0x69,
    "f14": 0x6B,
    "scrolllock": 0x6B,
    "scroll_lock": 0x6B,
    "f15": 0x71,
    "pause": 0x71,
    "kp0": 0x52,
    "kp_0": 0x52,
    "kp1": 0x53,
    "kp_1": 0x53,
    "kp2": 0x54,
    "kp_2": 0x54,
    "kp3": 0x55,
    "kp_3": 0x55,
    "kp4": 0x56,
    "kp_4": 0x56,
    "kp5": 0x57,
    "kp_5": 0x57,
    "kp6": 0x58,
    "kp_6": 0x58,
    "kp7": 0x59,
    "kp_7": 0x59,
    "kp8": 0x5B,
    "kp_8": 0x5B,
    "kp9": 0x5C,
    "kp_9": 0x5C,
    "kp.": 0x41,
    "kp_period": 0x41,
    "kp_decimal": 0x41,
    "kp+": 0x45,
    "kp_plus": 0x45,
    "kp-": 0x4E,
    "kp_minus": 0x4E,
    "kp*": 0x43,
    "kp_multiply": 0x43,
    "kp/": 0x4B,
    "kp_divide": 0x4B,
    "kp_enter": 0x4C,
    "kp-enter": 0x4C,
    "kp=": 0x51,
    "kp_equals": 0x51,
    "grave": 0x32,
    "minus": 0x1B,
    "equal": 0x18,
    "equals": 0x18,
    "leftbracket": 0x21,
    "lbracket": 0x21,
    "bracketleft": 0x21,
    "rightbracket": 0x1E,
    "rbracket": 0x1E,
    "bracketright": 0x1E,
    "backslash": 0x2A,
    "semicolon": 0x29,
    "apostrophe": 0x27,
    "quote": 0x27,
    "comma": 0x2B,
    "period": 0x2F,
    "dot": 0x2F,
    "slash": 0x2C,
}

_SHIFTED_NAMED_KEYCODES: dict[str, int] = {
    name: _UNSHIFTED_CHAR_KEYCODES[base]
    for base, name in SHIFTED_PUNCTUATION.values()
}


def resolve_mac_key_chord(name: str) -> tuple[list[int], int]:
    """Resolve a VNC-style key or chord name to ``(modifier_mac_keycodes, mac_keycode)``."""
    if not isinstance(name, str) or not name:
        raise ValueError(f"key name must be a non-empty string, got {name!r}")
    if len(name) == 1:
        if name in _UNSHIFTED_CHAR_KEYCODES:
            return [], _UNSHIFTED_CHAR_KEYCODES[name]
        if name in _SHIFTED_CHAR_KEYCODES:
            return [0x38], _SHIFTED_CHAR_KEYCODES[name]
        raise ValueError(f"unsupported key character: {name!r}")

    lower = name.lower()
    if lower in _NAMED_KEYCODES:
        return [], _NAMED_KEYCODES[lower]
    if lower in _SHIFTED_NAMED_KEYCODES:
        return [0x38], _SHIFTED_NAMED_KEYCODES[lower]

    mods: list[int] = []
    rest = name
    while "-" in rest:
        head, tail = rest.split("-", 1)
        mod_code = _MODIFIER_KEYCODES.get(head.lower())
        if mod_code is None or not tail:
            break
        if mod_code not in mods:
            mods.append(mod_code)
        rest = tail

    if not mods:
        raise ValueError(f"unknown key name: {name!r}")

    if len(rest) == 1:
        if rest in _UNSHIFTED_CHAR_KEYCODES:
            return mods, _UNSHIFTED_CHAR_KEYCODES[rest]
        if rest in _SHIFTED_CHAR_KEYCODES:
            if not any(m in _SHIFT_MODIFIER_CODES for m in mods):
                mods.append(0x38)
            return mods, _SHIFTED_CHAR_KEYCODES[rest]
        raise ValueError(f"unsupported key character in chord {name!r}: {rest!r}")

    rest_lower = rest.lower()
    if rest_lower in _NAMED_KEYCODES:
        return mods, _NAMED_KEYCODES[rest_lower]
    if rest_lower in _SHIFTED_NAMED_KEYCODES:
        if not any(m in _SHIFT_MODIFIER_CODES for m in mods):
            mods.append(0x38)
        return mods, _SHIFTED_NAMED_KEYCODES[rest_lower]
    raise ValueError(f"unknown key {rest!r} in chord {name!r}")


def _raw_char_mac_keycode(ch: str) -> int:
    if len(ch) != 1:
        raise ValueError(f"expected single character, got {ch!r}")
    if ch in _UNSHIFTED_CHAR_KEYCODES:
        return _UNSHIFTED_CHAR_KEYCODES[ch]
    if ch in _SHIFTED_CHAR_KEYCODES:
        return _SHIFTED_CHAR_KEYCODES[ch]
    raise ValueError(f"unsupported key character: {ch!r}")


class _GuardedRpcKeyboard:
    """Check custody (`guard.action(...)`) around each resolved RPC keystroke."""

    def __init__(self, console: "RpcConsole", guard: Any) -> None:
        self._console = console
        self._guard = guard

    def key(self, name: str) -> None:
        self._guard.action(lambda: self._console.key(name))

    def key_down(self, name: str) -> None:
        self._guard.action(lambda: self._console.key_down(name))

    def key_up(self, name: str) -> None:
        self._guard.action(lambda: self._console.key_up(name))

    def type_text(self, text: str, delay: float = 0.0) -> None:
        for ch in text:
            resolve_mac_key_chord(ch)
        for ch in text:
            self._guard.action(lambda ch=ch: self._console.key(ch))
            if delay:
                time.sleep(delay)

    def type_text_with_modifier(
        self, text: str, modifier: str, delay: float = 0.12
    ) -> None:
        for ch in text:
            _raw_char_mac_keycode(ch)
        self.key_down(modifier)
        try:
            time.sleep(delay)
            for ch in text:
                self._guard.action(
                    lambda ch=ch: self._console._press_raw_char(ch)
                )
                time.sleep(delay)
        finally:
            self.key_up(modifier)
            time.sleep(delay)


@dataclass(frozen=True)
class ConsoleFrameHeader:
    version: int
    session: int
    generation: int
    sequence: int
    width: int
    height: int
    stride: int
    size: int


@dataclass(frozen=True)
class ConsoleSessionBinding:
    """Immutable session/epoch/generation/geometry snapshot for stale-session checks."""

    session_id: int
    peer_pid: int | None
    epoch: int
    generation: int | None
    canvas_size: tuple[int, int] | None
    guest_geometry: tuple[int, int] | None


@dataclass
class ConsoleFrameSnapshot:
    header: ConsoleFrameHeader
    image: Any  # PIL.Image.Image (RGB)
    frame_hash: int


def map_region_to_canvas(
    box: tuple[int, int, int, int],
    guest_size: tuple[int, int] | None,
    canvas_size: tuple[int, int],
) -> tuple[int, int, int, int]:
    """Validate and map a ``(left, top, right, bottom)`` rect to canvas crop bounds."""
    if (
        not isinstance(box, tuple)
        or len(box) != 4
        or any(type(value) is not int for value in box)
    ):
        raise ValueError(
            f"region box must be 4 integers (left, top, right, bottom), got {box!r}"
        )
    left, top, right, bottom = box
    cw, ch = canvas_size
    if cw <= 0 or ch <= 0:
        raise ValueError(f"canvas size must be positive, got {canvas_size!r}")
    if left < 0 or top < 0 or right <= left or bottom <= top:
        raise ValueError(f"invalid capture region box {box!r}")

    if guest_size is None:
        ref_w, ref_h = cw, ch
    else:
        gw, gh = guest_size
        if gw <= 0 or gh <= 0:
            raise ValueError(f"guest geometry must be positive, got {guest_size!r}")
        ref_w, ref_h = gw, gh

    if right > ref_w or bottom > ref_h:
        raise ValueError(f"region box {box!r} exceeds {ref_w}x{ref_h} bounds")

    if (ref_w, ref_h) == (cw, ch):
        return (left, top, right, bottom)

    mapped_left = map_display_axis(left, ref_w, cw)
    mapped_top = map_display_axis(top, ref_h, ch)
    mapped_right = map_display_axis(right - 1, ref_w, cw) + 1
    mapped_bottom = map_display_axis(bottom - 1, ref_h, ch) + 1
    return (
        max(0, min(mapped_left, cw)),
        max(0, min(mapped_top, ch)),
        max(0, min(mapped_right, cw)),
        max(0, min(mapped_bottom, ch)),
    )


def frame_rgb_fnv1a64(width: int, height: int, pixels: bytes) -> int:
    """Hash the exact decoded VNC RGB contract shared with vnc_server.cpp."""
    value = 0xCBF29CE484222325
    for byte in width.to_bytes(4, "big") + height.to_bytes(4, "big") + pixels:
        value ^= byte
        value = (value * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def map_display_axis(value: int, from_extent: int, to_extent: int) -> int:
    """Map one pointer axis between display extents exactly as the emulator does.

    Mirrors map_display_axis() in SheepShaver/src/SDL/video_sdl3.cpp (endpoints map to
    endpoints, rounded). The emulator applies the inverse (host canvas -> guest) in
    ati_host_to_guest_point(), so sending this forward mapping lands on the guest pixel.
    """
    if from_extent <= 1 or to_extent <= 1:
        return value
    value = max(0, min(value, from_extent - 1))
    return (value * (to_extent - 1) + (from_extent - 1) // 2) // (from_extent - 1)


def _darwin_getpeereid(sock: socket.socket) -> tuple[int, int]:
    global _LIBC_GETPEEREID
    if _LIBC_GETPEEREID is None:
        libc_path = ctypes.util.find_library("c") or "libc.dylib"
        libc = ctypes.CDLL(libc_path, use_errno=True)
        fn = libc.getpeereid
        fn.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32)]
        fn.restype = ctypes.c_int
        _LIBC_GETPEEREID = fn
    uid = ctypes.c_uint32()
    gid = ctypes.c_uint32()
    ctypes.set_errno(0)
    if _LIBC_GETPEEREID(sock.fileno(), ctypes.byref(uid), ctypes.byref(gid)) != 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err) if err else "getpeereid failed")
    return int(uid.value), int(gid.value)


def peer_credentials(sock: socket.socket) -> tuple[int, int]:
    """Return ``(uid, pid)`` of the connected Unix-domain socket peer."""
    if sys.platform == "darwin":
        uid, _gid = _darwin_getpeereid(sock)
        pid = int(sock.getsockopt(DARWIN_SOL_LOCAL, DARWIN_LOCAL_PEERPID))
        return uid, pid
    if sys.platform.startswith("linux"):
        raw = sock.getsockopt(socket.SOL_SOCKET, LINUX_SO_PEERCRED, _UCRED_STRUCT.size)
        if len(raw) != _UCRED_STRUCT.size:
            raise OSError(f"unexpected SO_PEERCRED length {len(raw)}")
        pid, uid, _gid = _UCRED_STRUCT.unpack(raw)
        return int(uid), int(pid)
    raise ConsoleFrameError(f"peer credential verification unsupported on platform {sys.platform!r}")


def _verify_peer(sock: socket.socket, expected_peer_pid: int | None) -> int:
    try:
        uid, pid = peer_credentials(sock)
    except OSError as exc:
        kind = ConsoleSenderGoneError if exc.errno == errno.ENOTCONN else ConsoleFrameError
        raise kind(f"failed to query peer credentials: {exc}") from exc
    if uid != os.geteuid():
        raise ConsoleFrameError(
            f"peer EUID mismatch: got {uid}, expected {os.geteuid()}"
        )
    if pid <= 0:
        raise ConsoleFrameError(f"invalid peer PID {pid}")
    if expected_peer_pid is not None and pid != expected_peer_pid:
        raise StaleConsoleSessionError(
            f"peer PID mismatch: got {pid}, expected {expected_peer_pid}",
            reason="exit",
            expected=expected_peer_pid,
            observed=pid,
        )
    return pid


def _validate_header(
    raw_bytes: bytes,
    *,
    expected_session: int | None = None,
) -> ConsoleFrameHeader:
    if len(raw_bytes) != CONSOLE_FRAME_HEADER_SIZE:
        raise ConsoleFrameError(
            f"invalid console frame header length {len(raw_bytes)} (expected {CONSOLE_FRAME_HEADER_SIZE})"
        )
    fields = CONSOLE_FRAME_HEADER_STRUCT.unpack(raw_bytes)
    header = ConsoleFrameHeader(*fields)
    if header.version != CONSOLE_FRAME_VERSION:
        raise ConsoleFrameError(f"unsupported console frame version {header.version}")
    if header.session == 0:
        raise ConsoleFrameError("console frame session must be non-zero")
    if expected_session is not None and header.session != expected_session:
        raise StaleConsoleSessionError(
            f"console frame session mismatch: got {header.session}, expected {expected_session}",
            reason="session_mismatch",
            expected=expected_session,
            observed=header.session,
        )
    if header.generation == 0 or header.sequence == 0:
        raise ConsoleFrameError(
            f"console frame generation/sequence must be non-zero "
            f"(generation={header.generation}, sequence={header.sequence})"
        )
    if (
        header.width == 0
        or header.height == 0
        or header.width > CONSOLE_FRAME_MAX_DIMENSION
        or header.height > CONSOLE_FRAME_MAX_DIMENSION
    ):
        raise ConsoleFrameError(
            f"invalid console frame dimensions {header.width}x{header.height}"
        )
    if header.width * header.height > CONSOLE_FRAME_MAX_PIXELS:
        raise ConsoleFrameError(
            f"console frame pixel count {header.width * header.height} exceeds "
            f"max {CONSOLE_FRAME_MAX_PIXELS}"
        )
    row_bytes = header.width * 4
    if header.stride < row_bytes:
        raise ConsoleFrameError(
            f"console frame stride {header.stride} smaller than row bytes {row_bytes}"
        )
    expected_size = header.stride * header.height
    if header.size != expected_size or header.size == 0 or header.size > CONSOLE_FRAME_MAX_BYTES:
        raise ConsoleFrameError(
            f"invalid console frame size {header.size} for {header.width}x{header.height} "
            f"stride {header.stride}"
        )
    return header


def _snapshot_size_matches(object_size: int, payload_size: int) -> bool:
    if object_size < payload_size:
        return False
    padding = object_size - payload_size
    if padding == 0:
        return True
    # Darwin shm_open reports the backing page-rounded extent when payload_size
    # is not page-aligned. Accept only exact round-up to one host page.
    if sys.platform != "darwin":
        return False
    page_size = os.sysconf("SC_PAGESIZE")
    if page_size <= 0:
        return False
    remainder = payload_size % page_size
    return remainder != 0 and padding == page_size - remainder


def _snapshot_mode_valid(mode: int) -> bool:
    if sys.platform == "darwin":
        # Darwin shm_open objects have S_IFMT == 0; allow regular files too for
        # portable tests while rejecting pipes, sockets, dirs, and devices.
        return stat.S_IFMT(mode) == 0 or stat.S_ISREG(mode)
    return stat.S_ISREG(mode)


def _decode_bgra_mmap(header: ConsoleFrameHeader, fd: int) -> ConsoleFrameSnapshot:
    from PIL import Image

    flags = fcntl.fcntl(fd, fcntl.F_GETFL)
    if (flags & os.O_ACCMODE) != os.O_RDONLY:
        raise ConsoleFrameError("console frame descriptor must be O_RDONLY")
    os.set_inheritable(fd, False)

    status = os.fstat(fd)
    if status.st_uid != os.geteuid():
        raise ConsoleFrameError(
            f"console frame descriptor UID {status.st_uid} != euid {os.geteuid()}"
        )
    if not _snapshot_mode_valid(status.st_mode):
        raise ConsoleFrameError(
            f"console frame descriptor has invalid st_mode {oct(status.st_mode)}"
        )
    if not _snapshot_size_matches(status.st_size, header.size):
        raise ConsoleFrameError(
            f"console frame size mismatch: fstat={status.st_size}, header={header.size}"
        )

    mm = mmap.mmap(fd, header.size, flags=mmap.MAP_SHARED, prot=mmap.PROT_READ)
    try:
        image = Image.frombuffer(
            "RGB",
            (header.width, header.height),
            mm,
            "raw",
            "BGRX",
            header.stride,
            1,
        ).copy()
    finally:
        mm.close()

    frame_hash = frame_rgb_fnv1a64(image.width, image.height, image.tobytes())
    return ConsoleFrameSnapshot(header=header, image=image, frame_hash=frame_hash)


def _write_png_atomic(image: Any, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dest.name}.", suffix=".tmp", dir=str(dest.parent))
    tmp_path = Path(tmp_name)
    try:
        os.close(fd)
        image.save(tmp_path, format="PNG")
        os.replace(tmp_path, dest)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


class ConsoleFrameClient:
    """Private ``0700``/``0600`` AF_UNIX + ``SCM_RIGHTS`` receiver for ``METHOD_CONSOLE_FRAME``."""

    sender_gone_retries = 0     # of every client in this process: a session can attach several

    def __init__(
        self,
        *,
        expected_peer_pid: int | None = None,
        timeout: float = 5.0,
        retry_interval: float = 0.02,
        socket_dir: Path | str | None = None,
    ) -> None:
        if timeout <= 0:
            raise ValueError("ConsoleFrameClient timeout must be positive")
        if retry_interval <= 0:
            raise ValueError("ConsoleFrameClient retry_interval must be positive")
        self.expected_peer_pid = expected_peer_pid
        self.timeout = float(timeout)
        self.retry_interval = float(retry_interval)
        self._closed = False

        if socket_dir is None:
            base_dir = "/tmp" if Path("/tmp").is_dir() else None
            self._directory = Path(tempfile.mkdtemp(prefix="ss-frame.", dir=base_dir))
            self._owns_dir = True
        else:
            self._directory = Path(socket_dir)
            self._directory.mkdir(parents=True, exist_ok=True)
            os.chmod(self._directory, 0o700)
            self._owns_dir = False

        self._socket_path = self._directory / "frame"
        self._listener: socket.socket | None = None
        try:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                sock.bind(str(self._socket_path))
                os.chmod(self._socket_path, 0o600)
                sock.listen(4)
                sock.settimeout(self.timeout)
            except BaseException:
                sock.close()
                raise
            self._listener = sock
        except BaseException:
            self.close()
            raise

    @property
    def directory(self) -> Path:
        return self._directory

    @property
    def socket_path(self) -> Path:
        return self._socket_path

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        listener = self._listener
        self._listener = None
        if listener is not None:
            try:
                listener.close()
            except OSError:
                pass
        try:
            self._socket_path.unlink(missing_ok=True)
        except OSError:
            pass
        if self._owns_dir:
            try:
                self._directory.rmdir()
            except OSError:
                pass

    def __enter__(self) -> "ConsoleFrameClient":
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()

    def _drain_pending_connections(self) -> None:
        if self._listener is None:
            return
        prev_timeout = self._listener.gettimeout()
        try:
            self._listener.setblocking(False)
            for _ in range(4):
                try:
                    stale, _ = self._listener.accept()
                except BlockingIOError:
                    break
                except OSError:
                    break
                stale.close()
        finally:
            try:
                self._listener.settimeout(prev_timeout)
            except OSError:
                pass

    def receive_frame(
        self,
        conn: socket.socket,
        *,
        expected_session: int | None = None,
        expected_peer_pid: int | None = None,
        recv_timeout: float | None = None,
    ) -> ConsoleFrameSnapshot:
        """Authenticate peer, receive header + single SCM_RIGHTS FD, and decode BGRA8."""
        peer_pid = self.expected_peer_pid if expected_peer_pid is None else expected_peer_pid
        conn.settimeout(self.timeout if recv_timeout is None else recv_timeout)
        _verify_peer(conn, peer_pid)

        cmsg_space = socket.CMSG_SPACE(8 * array.array("i").itemsize)
        fds: list[int] = []
        try:
            msg, ancdata, msg_flags, _addr = conn.recvmsg(CONSOLE_FRAME_HEADER_SIZE, cmsg_space)
            for cmsg_level, cmsg_type, cmsg_data in ancdata:
                if cmsg_level == socket.SOL_SOCKET and cmsg_type == socket.SCM_RIGHTS:
                    arr = array.array("i")
                    usable = len(cmsg_data) - (len(cmsg_data) % arr.itemsize)
                    arr.frombytes(cmsg_data[:usable])
                    fds.extend(arr)
        except OSError as exc:
            for fd in fds:
                try:
                    os.close(fd)
                except OSError:
                    pass
            raise ConsoleFrameError(f"console frame recvmsg failed: {exc}") from exc

        primary_fd = fds[0] if fds else -1
        for extra_fd in fds[1:]:
            try:
                os.close(extra_fd)
            except OSError:
                pass

        try:
            if msg_flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC):
                raise ConsoleFrameError(
                    f"console frame recvmsg truncated (flags={msg_flags:#x})"
                )
            if len(fds) != 1 or primary_fd < 0:
                raise ConsoleFrameError(
                    f"console frame expected 1 SCM_RIGHTS descriptor, got {len(fds)}"
                )
            header = _validate_header(msg, expected_session=expected_session)
            return _decode_bgra_mmap(header, primary_fd)
        finally:
            if primary_fd >= 0:
                try:
                    os.close(primary_fd)
                except OSError:
                    pass

    def capture_frame(
        self,
        rpc_client: Any,
        *,
        session: int = 1,
        expected_peer_pid: int | None = None,
        timeout: float | None = None,
    ) -> ConsoleFrameSnapshot:
        """Capture one frame, asking again until ``timeout`` if the sender hung up too soon.

        The emulator holds its end open for 750 ms (``ns_console_peer_deadline``). On a busy host
        this process can be off the CPU for longer than that. Each repeat is counted in
        ``sender_gone_retries``, because it lengthens whatever the caller is timing.
        """
        effective_timeout = self.timeout if timeout is None else float(timeout)
        deadline = time.monotonic() + effective_timeout
        while True:
            try:
                return self._capture_frame_once(rpc_client, session, expected_peer_pid, deadline,
                                                effective_timeout)
            except ConsoleSenderGoneError:
                if time.monotonic() >= deadline:
                    raise
                ConsoleFrameClient.sender_gone_retries += 1

    def _capture_frame_once(
        self,
        rpc_client: Any,
        session: int,
        expected_peer_pid: int | None,
        deadline: float,
        effective_timeout: float,
    ) -> ConsoleFrameSnapshot:
        """Negotiate ``METHOD_CONSOLE_FRAME`` (retrying while status == 0) and decode SHM."""
        if self._closed or self._listener is None:
            raise ConsoleFrameError("ConsoleFrameClient is closed")
        if effective_timeout <= 0:
            raise ValueError("capture_frame timeout must be positive")
        self._drain_pending_connections()

        while True:
            status = int(rpc_client.invoke_console_frame(session, self._socket_path))
            if status == 1:
                break
            if status == 0:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(
                        f"METHOD_CONSOLE_FRAME remained pending after {effective_timeout:.2f}s"
                    )
                time.sleep(min(self.retry_interval, remaining))
                continue
            raise ConsoleFrameError(f"METHOD_CONSOLE_FRAME returned unavailable status {status}")

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"console frame accept timed out after {effective_timeout:.2f}s")

        self._listener.settimeout(remaining)
        try:
            conn, _ = self._listener.accept()
        except TimeoutError as exc:
            raise TimeoutError(
                f"timed out waiting for console frame sender on {self._socket_path}"
            ) from exc
        except OSError as exc:
            raise ConsoleFrameError(f"console frame accept failed: {exc}") from exc

        try:
            rem_recv = max(0.1, deadline - time.monotonic())
            return self.receive_frame(
                conn,
                expected_session=session,
                expected_peer_pid=expected_peer_pid,
                recv_timeout=rem_recv,
            )
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def capture(
        self,
        rpc_client: Any,
        path: Path | str,
        *,
        session: int = 1,
        expected_peer_pid: int | None = None,
        timeout: float | None = None,
    ) -> ConsoleFrameSnapshot:
        """Capture one frame via SHM and write its RGB PNG atomically to ``path``."""
        snap = self.capture_frame(
            rpc_client,
            session=session,
            expected_peer_pid=expected_peer_pid,
            timeout=timeout,
        )
        _write_png_atomic(snap.image, Path(path))
        return snap


class RpcConsole:
    """VNC-compatible console facade backed by C2.0 RPC + SHM ``METHOD_CONSOLE_FRAME``.

    Exposes frame capture (``capture``, ``capture_joined``, ``capture_region``),
    coordinate scaling (``set_guest_geometry``, ``canvas_point``), bounded input
    RPCs (``RPC_METHOD_INPUT_POINTER = 56``, ``RPC_METHOD_INPUT_BUTTON = 57``,
    ``RPC_METHOD_INPUT_KEY = 58``), pointer convergence (``wait_pointer_converged``,
    ``click_when_converged``), relative pointer and window RPCs
    (``mouse_motion_rel``, ``mouse_rel_mode``, ``cursor_point``,
    ``get_window_frame``, ``set_window_frame``, ``set_fullscreen``,
    ``wait_for_frame_resize``), deterministic stale-session validation, and
    ``close()`` without ever importing or starting Twisted's reactor.
    """

    joined_capture_enabled = True
    supports_rect_capture_region = True

    def __init__(
        self,
        rpc_client: Any,
        *,
        session_id: int = 1,
        expected_peer_pid: int | None = None,
        timeout: float = 5.0,
        owns_rpc: bool = False,
        frame_client: ConsoleFrameClient | None = None,
        epoch: int = 0,
    ) -> None:
        if session_id <= 0:
            raise ValueError("RpcConsole session_id must be a positive integer")
        if epoch < 0:
            raise ValueError("RpcConsole epoch must be non-negative")
        self._rpc = rpc_client
        self._session_id = int(session_id)
        if expected_peer_pid is None and hasattr(rpc_client, "peer_pid"):
            expected_peer_pid = int(rpc_client.peer_pid())
        self._expected_peer_pid = expected_peer_pid
        self._timeout = float(timeout)
        self._owns_rpc = bool(owns_rpc)
        self._owns_frame_client = frame_client is None
        self._frame_client = frame_client or ConsoleFrameClient(
            expected_peer_pid=expected_peer_pid,
            timeout=self._timeout,
        )
        self._epoch = int(epoch)
        self._guest_geometry: tuple[int, int] | None = None
        self._canvas_size: tuple[int, int] | None = None
        self._last_header: ConsoleFrameHeader | None = None
        self._window_frame: dict[str, Any] | None = None
        self._resize_count: int = 0
        self._closed: bool = False
        self._stale_reason: str | None = None
        self._stale_message: str = ""
        self._stale_expected: Any = None
        self._stale_observed: Any = None

    @property
    def session_id(self) -> int:
        return self._session_id

    @property
    def epoch(self) -> int:
        return self._epoch

    @property
    def expected_peer_pid(self) -> int | None:
        return self._expected_peer_pid

    @property
    def last_header(self) -> ConsoleFrameHeader | None:
        return self._last_header

    @property
    def frame_generation(self) -> int | None:
        return self._last_header.generation if self._last_header is not None else None

    @property
    def canvas_size(self) -> tuple[int, int] | None:
        return self._canvas_size

    @property
    def guest_geometry(self) -> tuple[int, int] | None:
        return self._guest_geometry

    @property
    def resize_count(self) -> int:
        return self._resize_count

    @property
    def is_stale(self) -> bool:
        return self._stale_reason is not None or self._closed

    def set_lifecycle_epoch(self, epoch: int) -> None:
        if epoch < 0:
            raise ValueError("epoch must be non-negative")
        self._epoch = int(epoch)

    def invalidate(
        self,
        reason: str = "exit",
        detail: str = "",
        *,
        expected: Any = None,
        observed: Any = None,
    ) -> None:
        """Mark this console handle permanently stale with a deterministic ``reason``."""
        if self._stale_reason is not None:
            return
        self._stale_reason = reason
        self._stale_message = detail or f"console session invalidated ({reason})"
        self._stale_expected = expected
        self._stale_observed = observed

    def _check_active(self) -> None:
        if self._stale_reason is not None:
            raise StaleConsoleSessionError(
                self._stale_message,
                reason=self._stale_reason,
                expected=self._stale_expected,
                observed=self._stale_observed,
            )
        if self._closed:
            raise StaleConsoleSessionError("RpcConsole is closed", reason="closed")
        if self._expected_peer_pid is not None and hasattr(self._rpc, "peer_pid"):
            try:
                actual_pid = int(self._rpc.peer_pid())
            except (OSError, EOFError) as exc:
                self.invalidate(
                    "exit",
                    f"console peer exited ({exc})",
                    expected=self._expected_peer_pid,
                    observed=None,
                )
                raise StaleConsoleSessionError(
                    self._stale_message,
                    reason="exit",
                    expected=self._expected_peer_pid,
                    observed=None,
                ) from exc
            except RuntimeError as exc:
                msg = str(exc)
                if "peer" in msg or "closed" in msg:
                    self.invalidate(
                        "exit",
                        f"console peer unavailable ({msg})",
                        expected=self._expected_peer_pid,
                        observed=None,
                    )
                    raise StaleConsoleSessionError(
                        self._stale_message,
                        reason="exit",
                        expected=self._expected_peer_pid,
                        observed=None,
                    ) from exc
                raise
            if actual_pid != self._expected_peer_pid:
                self.invalidate(
                    "exit",
                    f"peer PID mismatch: got {actual_pid}, expected {self._expected_peer_pid}",
                    expected=self._expected_peer_pid,
                    observed=actual_pid,
                )
                raise StaleConsoleSessionError(
                    self._stale_message,
                    reason="exit",
                    expected=self._expected_peer_pid,
                    observed=actual_pid,
                )

    def session_binding(self) -> ConsoleSessionBinding:
        """Capture an immutable binding of session, PID, epoch, generation, and geometry."""
        self._check_active()
        return ConsoleSessionBinding(
            session_id=self._session_id,
            peer_pid=self._expected_peer_pid,
            epoch=self._epoch,
            generation=self.frame_generation,
            canvas_size=self._canvas_size,
            guest_geometry=self._guest_geometry,
        )

    def verify_binding(self, binding: ConsoleSessionBinding) -> None:
        """Reject with ``StaleConsoleSessionError`` if session/PID/epoch/generation drifted."""
        self._check_active()
        if binding.peer_pid is not None and self._expected_peer_pid != binding.peer_pid:
            raise StaleConsoleSessionError(
                f"peer PID changed from {binding.peer_pid} to {self._expected_peer_pid}",
                reason="exit",
                expected=binding.peer_pid,
                observed=self._expected_peer_pid,
            )
        if binding.epoch != self._epoch or binding.session_id != self._session_id:
            raise StaleConsoleSessionError(
                f"console session restarted (expected session={binding.session_id} epoch={binding.epoch}, "
                f"got session={self._session_id} epoch={self._epoch})",
                reason="restart",
                expected=(binding.session_id, binding.epoch),
                observed=(self._session_id, self._epoch),
            )
        if (
            binding.generation is not None
            and self.frame_generation is not None
            and self.frame_generation != binding.generation
        ):
            raise StaleConsoleSessionError(
                f"console frame generation changed from {binding.generation} to {self.frame_generation}",
                reason="resize",
                expected=binding.generation,
                observed=self.frame_generation,
            )
        if (
            binding.canvas_size is not None
            and self._canvas_size is not None
            and self._canvas_size != binding.canvas_size
        ):
            raise StaleConsoleSessionError(
                f"console canvas size changed from {binding.canvas_size} to {self._canvas_size}",
                reason="resize",
                expected=binding.canvas_size,
                observed=self._canvas_size,
            )

    def verify_session(
        self,
        *,
        expected_session: int | None = None,
        expected_epoch: int | None = None,
        expected_generation: int | None = None,
        expected_size: tuple[int, int] | None = None,
    ) -> None:
        """Explicitly verify session, epoch, peer PID, generation, and canvas size."""
        self._check_active()
        if expected_session is not None and self._session_id != expected_session:
            raise StaleConsoleSessionError(
                f"console session mismatch: got {self._session_id}, expected {expected_session}",
                reason="restart",
                expected=expected_session,
                observed=self._session_id,
            )
        if expected_epoch is not None and self._epoch != expected_epoch:
            raise StaleConsoleSessionError(
                f"console epoch mismatch: got {self._epoch}, expected {expected_epoch}",
                reason="restart",
                expected=expected_epoch,
                observed=self._epoch,
            )
        if (
            expected_generation is not None
            and self.frame_generation is not None
            and self.frame_generation != expected_generation
        ):
            raise StaleConsoleSessionError(
                f"console generation mismatch: got {self.frame_generation}, expected {expected_generation}",
                reason="resize",
                expected=expected_generation,
                observed=self.frame_generation,
            )
        if (
            expected_size is not None
            and self._canvas_size is not None
            and self._canvas_size != expected_size
        ):
            raise StaleConsoleSessionError(
                f"console size mismatch: got {self._canvas_size}, expected {expected_size}",
                reason="resize",
                expected=expected_size,
                observed=self._canvas_size,
            )

    def set_guest_geometry(self, width: int | None, height: int | None) -> None:
        if width and height and width > 0 and height > 0:
            self._guest_geometry = (int(width), int(height))
        else:
            self._guest_geometry = None

    def set_canvas_size(self, width: int | None, height: int | None) -> None:
        if width and height and width > 0 and height > 0:
            self._canvas_size = (int(width), int(height))
        else:
            self._canvas_size = None

    def canvas_point(self, x: int, y: int) -> tuple[int, int]:
        geometry = self._guest_geometry
        if geometry is None:
            return x, y
        guest_w, guest_h = geometry
        if not (0 <= x < guest_w and 0 <= y < guest_h):
            raise ValueError(
                f"guest pointer point ({x},{y}) is outside {guest_w}x{guest_h} screen"
            )
        canvas = self._canvas_size
        if canvas is None or canvas == (guest_w, guest_h):
            return x, y
        canvas_w, canvas_h = canvas
        if canvas_w <= 0 or canvas_h <= 0:
            return x, y
        return (
            map_display_axis(x, guest_w, canvas_w),
            map_display_axis(y, guest_h, canvas_h),
        )

    def _capture_snapshot(
        self,
        *,
        expected_generation: int | None = None,
        expected_binding: ConsoleSessionBinding | None = None,
        timeout: float | None = None,
    ) -> ConsoleFrameSnapshot:
        self._check_active()
        if expected_binding is not None:
            self.verify_binding(expected_binding)
        snap = self._frame_client.capture_frame(
            self._rpc,
            session=self._session_id,
            expected_peer_pid=self._expected_peer_pid,
            timeout=self._timeout if timeout is None else float(timeout),
        )
        header = snap.header
        prev = self._last_header
        if prev is not None:
            if header.generation < prev.generation or (
                header.generation == prev.generation and header.sequence < prev.sequence
            ):
                raise StaleConsoleSessionError(
                    f"console frame regressed from gen={prev.generation} seq={prev.sequence} "
                    f"to gen={header.generation} seq={header.sequence}",
                    reason="stale_frame",
                    expected=(prev.generation, prev.sequence),
                    observed=(header.generation, header.sequence),
                )
            if (
                header.generation != prev.generation
                or (header.width, header.height) != (prev.width, prev.height)
            ):
                self._resize_count += 1
        self._last_header = header
        self._canvas_size = (header.width, header.height)
        if expected_generation is not None and header.generation != expected_generation:
            raise StaleConsoleSessionError(
                f"console frame generation changed from {expected_generation} to {header.generation}",
                reason="resize",
                expected=expected_generation,
                observed=header.generation,
            )
        if expected_binding is not None:
            self.verify_binding(expected_binding)
        return snap

    def capture(
        self,
        path: Path | str,
        *,
        expected_generation: int | None = None,
        expected_binding: ConsoleSessionBinding | None = None,
        timeout: float | None = None,
    ) -> None:
        snap = self._capture_snapshot(
            expected_generation=expected_generation,
            expected_binding=expected_binding,
            timeout=timeout,
        )
        _write_png_atomic(snap.image, Path(path))

    def capture_joined(
        self,
        path: Path | str,
        *,
        expected_generation: int | None = None,
        expected_binding: ConsoleSessionBinding | None = None,
        timeout: float | None = None,
    ) -> dict[str, Any]:
        snap = self._capture_snapshot(
            expected_generation=expected_generation,
            expected_binding=expected_binding,
            timeout=timeout,
        )
        _write_png_atomic(snap.image, Path(path))
        digest = f"{snap.frame_hash:016x}"
        return {
            "frame_hash": digest,
            "rgb_fnv1a64": digest,
            "width": snap.header.width,
            "height": snap.header.height,
            "generation": snap.header.generation,
            "sequence": snap.header.sequence,
            "session": snap.header.session,
            "transport": "shm",
        }

    def capture_region(
        self,
        box_or_path: tuple[int, int, int, int] | Path | str,
        x: int | None = None,
        y: int | None = None,
        width: int | None = None,
        height: int | None = None,
        *,
        path: Path | str | None = None,
        guest_geometry: tuple[int, int] | None = None,
        expected_generation: int | None = None,
        expected_binding: ConsoleSessionBinding | None = None,
        timeout: float | None = None,
    ) -> Any:
        """Capture and crop a joined SHM frame with bounds validation.

        Supports both transport-neutral ``(left, top, right, bottom)`` rect
        semantics matching ``UiDriver.capture_region`` (mapping guest coords
        when ``guest_geometry`` or ``set_guest_geometry`` is active) and
        ``Vnc.capture_region(path, x, y, width, height)`` canvas coordinates.
        """
        if isinstance(box_or_path, (str, os.PathLike)):
            if path is not None:
                raise ValueError("pass either positional path or keyword path, not both")
            coords = (x, y, width, height)
            if any(type(v) is not int for v in coords):
                raise ValueError(
                    f"capture_region(path, x, y, width, height) requires 4 integer coords, got {coords!r}"
                )
            assert x is not None and y is not None and width is not None and height is not None
            if x < 0 or y < 0 or width <= 0 or height <= 0:
                raise ValueError(f"invalid capture region rect {(x, y, width, height)!r}")
            box: tuple[int, int, int, int] = (x, y, x + width, y + height)
            dest_path: Path | str | None = box_or_path
            use_guest_geom = guest_geometry
        else:
            if any(v is not None for v in (x, y, width, height)):
                raise ValueError(
                    "positional x/y/width/height are valid only when the first arg is a path"
                )
            box = box_or_path
            dest_path = path
            use_guest_geom = (
                self._guest_geometry if guest_geometry is None else guest_geometry
            )
            # Validate rect shape/bounds up front before RPC/SHM capture.
            if (
                not isinstance(box, tuple)
                or len(box) != 4
                or any(type(v) is not int for v in box)
            ):
                raise ValueError(
                    f"region box must be 4 integers (left, top, right, bottom), got {box!r}"
                )
            if box[0] < 0 or box[1] < 0 or box[2] <= box[0] or box[3] <= box[1]:
                raise ValueError(f"invalid capture region box {box!r}")
            if use_guest_geom is not None:
                map_region_to_canvas(box, None, use_guest_geom)

        snap = self._capture_snapshot(
            expected_generation=expected_generation,
            expected_binding=expected_binding,
            timeout=timeout,
        )
        crop_box = map_region_to_canvas(
            box,
            use_guest_geom,
            (snap.header.width, snap.header.height),
        )
        cropped = snap.image.crop(crop_box)
        if dest_path is not None:
            _write_png_atomic(cropped, Path(dest_path))
        return cropped

    def sync_window_frame(self) -> dict[str, Any]:
        """Read ``get_window_frame()`` and update cached window metadata."""
        self._check_active()
        info = self._rpc.get_window_frame()
        self._window_frame = dict(info)
        w = info.get("width")
        h = info.get("height")
        if self._canvas_size is None and isinstance(w, int) and isinstance(h, int) and w > 0 and h > 0:
            self._canvas_size = (w, h)
        return info

    def wait_for_frame_resize(
        self,
        *,
        min_generation: int | None = None,
        expected_size: tuple[int, int] | None = None,
        timeout: float | None = None,
        poll_interval: float = 0.05,
        path: Path | str | None = None,
    ) -> ConsoleFrameSnapshot:
        """Wait until SHM frames reflect a resize/fullscreen generation or target size."""
        self._check_active()
        effective_timeout = self._timeout if timeout is None else float(timeout)
        if effective_timeout <= 0:
            raise ValueError("wait_for_frame_resize timeout must be positive")
        if min_generation is None and expected_size is None:
            prev_gen = self.frame_generation or 0
            min_generation = prev_gen + 1
        deadline = time.monotonic() + effective_timeout
        last_header: ConsoleFrameHeader | None = None
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            snap = self._capture_snapshot(timeout=remaining)
            last_header = snap.header
            gen_ok = min_generation is None or snap.header.generation >= min_generation
            size_ok = expected_size is None or (snap.header.width, snap.header.height) == expected_size
            if gen_ok and size_ok:
                if path is not None:
                    _write_png_atomic(snap.image, Path(path))
                return snap
            rem = deadline - time.monotonic()
            if rem <= 0:
                break
            if poll_interval > 0:
                time.sleep(min(poll_interval, rem))
        raise TimeoutError(
            f"console frame resize did not settle (expected gen>={min_generation} "
            f"size={expected_size}; last={last_header})"
        )

    def mouse_motion_rel(self, dx: int, dy: int) -> None:
        self._check_active()
        self._rpc.mouse_motion_rel(dx, dy)

    def mouse_rel_mode(self, enabled: bool) -> None:
        self._check_active()
        self._rpc.mouse_rel_mode(enabled)

    def cursor_point(self) -> tuple[int, int] | None:
        self._check_active()
        return self._rpc.cursor_point()

    def get_window_frame(self) -> dict[str, Any]:
        return self.sync_window_frame()

    def set_window_frame(
        self, x: int, y: int, width: int, height: int, set_pos: bool = True
    ) -> None:
        self._check_active()
        self._rpc.set_window_frame(x, y, width, height, set_pos)

    def set_fullscreen(self, want: bool | int | None = None) -> None:
        self._check_active()
        self._rpc.set_fullscreen(want)

    def pointer_move(self, x: int, y: int) -> None:
        self._check_active()
        cx, cy = self.canvas_point(x, y)
        self._rpc.input_pointer(cx, cy)

    def move(self, x: int, y: int, settle: float = 0.2) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)

    def wait_pointer_converged(
        self,
        x: int,
        y: int,
        *,
        timeout: float = 3.0,
        tolerance: int = DEFAULT_POINTER_TOLERANCE_PX,
        poll_interval: float = 0.1,
    ) -> tuple[int, int]:
        """Drive pointer toward ``(x, y)`` and confirm ``cursor_point()`` is within ``tolerance``."""
        if tolerance < 0:
            raise ValueError(f"tolerance must be non-negative, got {tolerance!r}")
        if timeout <= 0:
            raise ValueError(f"timeout must be positive, got {timeout!r}")
        deadline = time.monotonic() + float(timeout)
        last_pt: tuple[int, int] | None = None
        while True:
            self.pointer_move(x, y)
            last_pt = self.cursor_point()
            if (
                last_pt is not None
                and abs(last_pt[0] - x) <= tolerance
                and abs(last_pt[1] - y) <= tolerance
            ):
                return last_pt
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(
                    f"guest cursor did not converge to ({x},{y}) within tolerance={tolerance}px "
                    f"in {timeout:.2f}s (last cursor_point={last_pt})"
                )
            if poll_interval > 0:
                time.sleep(min(poll_interval, remaining))

    def _drag_to(
        self,
        from_x: int,
        from_y: int,
        to_x: int,
        to_y: int,
        *,
        step_delay: float = 0.01,
    ) -> None:
        distance = max(abs(to_x - from_x), abs(to_y - from_y))
        if distance <= 0:
            self.pointer_move(to_x, to_y)
            return
        steps = min(MENU_DRAG_MAX_STEPS, distance)
        for idx in range(1, steps + 1):
            ix = from_x + ((to_x - from_x) * idx + steps // 2) // steps
            iy = from_y + ((to_y - from_y) * idx + steps // 2) // steps
            self.pointer_move(ix, iy)
            if step_delay and idx < steps:
                time.sleep(step_delay)

    def _drag_from_title(
        self, title_x: int, title_y: int, x: int, y: int, *, step_delay: float = 0.01
    ) -> None:
        """Drag from a menu title to a point in its menu: straight down, then across.

        A diagonal path to one of the top rows runs along the menu bar. It crosses the next
        title, opens that menu, and the release then chooses from the wrong menu.
        """
        if x != title_x and y != title_y:
            self._drag_to(title_x, title_y, title_x, y, step_delay=step_delay)
            title_y = y
        self._drag_to(title_x, title_y, x, y, step_delay=step_delay)

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        self._rpc.input_button(0, 0)

    def mouse_down(self, button: int = 1) -> None:
        b = int(button)
        if not (1 <= b <= 3):
            raise ValueError(f"mouse_down expected button 1..3, got {button!r}")
        self._rpc.input_button(b - 1, 1)

    def mouse_up(self, button: int = 1) -> None:
        b = int(button)
        if not (1 <= b <= 3):
            raise ValueError(f"mouse_up expected button 1..3, got {button!r}")
        self._rpc.input_button(b - 1, 0)

    def click_when_converged(
        self,
        x: int,
        y: int,
        *,
        settle: float = 3.0,
        verify_cursor: bool = False,
        tolerance: int = DEFAULT_POINTER_TOLERANCE_PX,
        poll_interval: float = 0.1,
    ) -> None:
        if verify_cursor:
            self.wait_pointer_converged(
                x,
                y,
                timeout=settle,
                tolerance=tolerance,
                poll_interval=poll_interval,
            )
            self._rpc.input_button(0, 1)
            self._rpc.input_button(0, 0)
            return
        self.click(x, y, settle=settle)

    def held_click(
        self, x: int, y: int, *, settle: float = 3.0, hold: float = 0.35
    ) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if hold:
                time.sleep(hold)
        finally:
            self._rpc.input_button(0, 0)

    def held_click_capture(
        self, x: int, y: int, path: str, *, settle: float = 3.0, hold: float = 0.35
    ) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if hold:
                time.sleep(hold)
            self.capture(path)
        finally:
            self._rpc.input_button(0, 0)

    def held_drag(
        self,
        start_x: int,
        start_y: int,
        end_x: int,
        end_y: int,
        *,
        settle: float = 3.0,
        hold: float = 0.35,
    ) -> None:
        self.canvas_point(end_x, end_y)
        self.pointer_move(start_x, start_y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if hold:
                time.sleep(hold)
            self._drag_to(
                start_x,
                start_y,
                end_x,
                end_y,
                step_delay=0.01 if (settle or hold) else 0.0,
            )
            if hold:
                time.sleep(hold)
        finally:
            self._rpc.input_button(0, 0)

    @staticmethod
    def build_polyline_gesture_steps(
        points: Sequence[tuple[int, int]],
        *,
        button: int = 0,
        start_dwell_ticks: int = 4,
        waypoint_dwell_ticks: int = 2,
        end_dwell_ticks: int = 4,
        max_segment_px: int = 8,
    ) -> list[dict[str, int]]:
        """Build bounded gesture steps for a held drag or polyline stroke.

        When ``max_segment_px > 0``, segments longer than ``max_segment_px`` are
        linearly subdivided into rounded waypoints so USB HID relative deltas stay
        inside the unaccelerated near-target band while remaining within the
        emulator's 128-step bound.
        """
        if not points:
            raise ValueError("polyline gesture requires at least one point")
        if button not in (0, 1, 2):
            raise ValueError(f"invalid mouse button {button!r}")
        mask = 1 << button
        sx, sy = int(points[0][0]), int(points[0][1])
        steps: list[dict[str, int]] = [
            {"x": sx, "y": sy, "buttons": mask, "dwell_ticks": int(start_dwell_ticks)}
        ]
        for idx in range(1, len(points)):
            ax, ay = int(points[idx - 1][0]), int(points[idx - 1][1])
            bx, by = int(points[idx][0]), int(points[idx][1])
            is_last = idx == len(points) - 1
            corner_dwell = int(end_dwell_ticks if is_last else waypoint_dwell_ticks)
            if max_segment_px > 0:
                span = max(abs(bx - ax), abs(by - ay))
                sub = max(1, (span + max_segment_px - 1) // max_segment_px)
                for k in range(1, sub + 1):
                    px = int(round(ax + (bx - ax) * (k / sub)))
                    py = int(round(ay + (by - ay) * (k / sub)))
                    if px == steps[-1]["x"] and py == steps[-1]["y"] and k < sub:
                        continue
                    steps.append({
                        "x": px,
                        "y": py,
                        "buttons": mask,
                        "dwell_ticks": corner_dwell if k == sub else 0,
                    })
            else:
                steps.append({"x": bx, "y": by, "buttons": mask, "dwell_ticks": corner_dwell})
        ex, ey = int(points[-1][0]), int(points[-1][1])
        steps.append({"x": ex, "y": ey, "buttons": 0, "dwell_ticks": 0})
        return steps

    def input_gesture(
        self,
        steps: Sequence[Mapping[str, Any]],
        *,
        path: str = "linear",
        tolerance_px: int = 0,
        settle_ticks: int = 1,
        stall_timeout_ms: int = 1500,
        wall_timeout_ms: int = 15000,
        allow_held_end: bool = False,
        map_canvas: bool = True,
    ) -> dict[str, Any]:
        """Run a bounded guest-timed native pointer gesture via RPC_METHOD_INPUT_GESTURE."""
        mapped_steps: list[dict[str, int]] = []
        for step in steps:
            x = int(step["x"])
            y = int(step["y"])
            if map_canvas:
                x, y = self.canvas_point(x, y)
            item = {
                "x": x,
                "y": y,
                "buttons": int(step["buttons"]),
            }
            if "dwell_ticks" in step:
                item["dwell_ticks"] = int(step["dwell_ticks"])
            mapped_steps.append(item)
        plan: dict[str, Any] = {
            "action": "run",
            "path": path,
            "steps": mapped_steps,
            "tolerance_px": int(tolerance_px),
            "settle_ticks": int(settle_ticks),
            "stall_timeout_ms": int(stall_timeout_ms),
            "wall_timeout_ms": int(wall_timeout_ms),
        }
        if allow_held_end:
            plan["allow_held_end"] = True
        return self._rpc.input_gesture(plan)

    def input_gesture_capabilities(self) -> dict[str, Any]:
        return self._rpc.input_gesture({"action": "capabilities"})

    def cancel_input_gesture(self) -> dict[str, Any]:
        return self._rpc.input_gesture({"action": "cancel"})

    def menu_select(
        self,
        menu_x: int,
        item_x: int,
        item_y: int,
        *,
        menu_y: int = 10,
        settle: float = 0.4,
    ) -> None:
        self.canvas_point(item_x, item_y)
        self.pointer_move(menu_x, menu_y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if settle:
                time.sleep(settle)
            self._drag_from_title(
                menu_x,
                menu_y,
                item_x,
                item_y,
                step_delay=0.01 if settle else 0.0,
            )
            if settle:
                time.sleep(settle)
        finally:
            self._rpc.input_button(0, 0)

    def open_menu_and_capture(
        self, menu_x: int, path: str, *, menu_y: int = 10, settle: float = 1.5
    ) -> None:
        self.pointer_move(menu_x, menu_y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if settle:
                time.sleep(settle)
            self.capture(path)
        finally:
            try:
                self.pointer_move(menu_x, menu_y)
            finally:
                if settle:
                    time.sleep(settle / 2)
                self._rpc.input_button(0, 0)

    def held_menu_review_select(
        self,
        origin_x: int,
        origin_y: int,
        path: str,
        review: Any,
        *,
        settle: float = 1.5,
    ) -> Any:
        self.pointer_move(origin_x, origin_y)
        if settle:
            time.sleep(settle)
        down = True
        try:
            self._rpc.input_button(0, 1)
            if settle:
                time.sleep(settle)
            self.capture(path)
            bounds = review(path)
            if (
                not isinstance(bounds, tuple)
                or len(bounds) != 4
                or any(type(value) is not int for value in bounds)
            ):
                raise ValueError("held-menu review did not return four integer bounds")
            left, top, right, bottom = bounds
            if left >= right or top >= bottom:
                raise ValueError("held-menu review returned an empty target")
            item_x, item_y = (left + right) // 2, (top + bottom) // 2
            self.canvas_point(item_x, item_y)
            self._drag_from_title(
                origin_x,
                origin_y,
                item_x,
                item_y,
                step_delay=0.01 if settle else 0.0,
            )
            if settle:
                time.sleep(settle)
            self._rpc.input_button(0, 0)
            down = False
            return bounds
        finally:
            if down:
                cleanup_errors: list[Exception] = []
                try:
                    self.pointer_move(origin_x, origin_y)
                except Exception as exc:
                    cleanup_errors.append(exc)
                try:
                    self._rpc.input_button(0, 0)
                except Exception as exc:
                    cleanup_errors.append(exc)
                if cleanup_errors:
                    raise HeldMenuCleanupError(
                        "held-menu cancellation transport failed; button state is unknown"
                    ) from cleanup_errors[0]

    def open_submenu_and_capture(
        self,
        menu_x: int,
        item_x: int,
        item_y: int,
        path: str,
        *,
        menu_y: int = 10,
        settle: float = 1.5,
    ) -> None:
        self.canvas_point(item_x, item_y)
        self.pointer_move(menu_x, menu_y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if settle:
                time.sleep(settle)
            self._drag_from_title(
                menu_x,
                menu_y,
                item_x,
                item_y,
                step_delay=0.01 if settle else 0.0,
            )
            if settle:
                time.sleep(settle)
            self.capture(path)
        finally:
            try:
                self.pointer_move(menu_x, menu_y)
            finally:
                if settle:
                    time.sleep(settle / 2)
                self._rpc.input_button(0, 0)

    def submenu_select(
        self,
        menu_x: int,
        parent_x: int,
        parent_y: int,
        item_x: int,
        item_y: int,
        *,
        menu_y: int = 10,
        settle: float = 1.0,
    ) -> None:
        guest_points = ((parent_x, parent_y), (item_x, parent_y), (item_x, item_y))
        for gx, gy in guest_points:
            self.canvas_point(gx, gy)
        self.pointer_move(menu_x, menu_y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        try:
            if settle:
                time.sleep(settle)
            cur_x, cur_y = menu_x, menu_y
            for gx, gy in guest_points:
                drag = self._drag_from_title if (cur_x, cur_y) == (menu_x, menu_y) else self._drag_to
                drag(
                    cur_x,
                    cur_y,
                    gx,
                    gy,
                    step_delay=0.01 if settle else 0.0,
                )
                if settle:
                    time.sleep(settle)
                cur_x, cur_y = gx, gy
        finally:
            self._rpc.input_button(0, 0)

    def _press_raw_char(self, ch: str) -> None:
        code = _raw_char_mac_keycode(ch)
        self._rpc.input_key(code, 1)
        self._rpc.input_key(code, 0)

    def key(self, name: str) -> None:
        self._check_active()
        mods, keycode = resolve_mac_key_chord(name)
        pressed: list[int] = []
        try:
            for mod in mods:
                self._rpc.input_key(mod, 1)
                pressed.append(mod)
            self._rpc.input_key(keycode, 1)
            self._rpc.input_key(keycode, 0)
        finally:
            for mod in reversed(pressed):
                self._rpc.input_key(mod, 0)

    def key_down(self, name: str) -> None:
        self._check_active()
        mods, keycode = resolve_mac_key_chord(name)
        pressed: list[int] = []
        try:
            for mod in mods:
                self._rpc.input_key(mod, 1)
                pressed.append(mod)
            self._rpc.input_key(keycode, 1)
        except BaseException:
            for mod in reversed(pressed):
                try:
                    self._rpc.input_key(mod, 0)
                except Exception:
                    pass
            raise

    def key_up(self, name: str) -> None:
        self._check_active()
        mods, keycode = resolve_mac_key_chord(name)
        self._rpc.input_key(keycode, 0)
        for mod in reversed(mods):
            self._rpc.input_key(mod, 0)

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self._check_active()
        for ch in text:
            resolve_mac_key_chord(ch)
        for ch in text:
            self.key(ch)
            if delay:
                time.sleep(delay)

    def type_text_with_modifier(
        self, text: str, modifier: str, delay: float = 0.12
    ) -> None:
        self._check_active()
        for ch in text:
            _raw_char_mac_keycode(ch)
        self.key_down(modifier)
        try:
            if delay:
                time.sleep(delay)
            for ch in text:
                self._press_raw_char(ch)
                if delay:
                    time.sleep(delay)
        finally:
            self.key_up(modifier)
            if delay:
                time.sleep(delay)

    def guarded_keyboard(self, guard: Any) -> _GuardedRpcKeyboard:
        return _GuardedRpcKeyboard(self, guard)

    def close(self, *, shutdown_reactor: bool = False) -> None:
        del shutdown_reactor
        if self._closed:
            return
        self._closed = True
        try:
            if self._owns_frame_client:
                self._frame_client.close()
        finally:
            if self._owns_rpc and self._rpc is not None:
                self._rpc.close()

    def __enter__(self) -> "RpcConsole":
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()
