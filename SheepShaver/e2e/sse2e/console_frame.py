"""Read-only SHM console frame client and VNC-compatible ``RpcConsole`` surface.

Implements the receiver half of ``RPC_METHOD_CONSOLE_FRAME = 46`` matching
``SheepShaver/src/include/console_frame.h`` and
``SheepStation/src-tauri/src/console_frame_shm.c``:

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
import fcntl
import mmap
import os
import socket
import stat
import struct
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any


CONSOLE_FRAME_VERSION = 1
CONSOLE_FRAME_MAX_DIMENSION = 4096
CONSOLE_FRAME_MAX_PIXELS = 4096 * 2160
CONSOLE_FRAME_MAX_BYTES = 256 * 1024 * 1024
CONSOLE_FRAME_HEADER_STRUCT = struct.Struct("<8Q")
CONSOLE_FRAME_HEADER_SIZE = CONSOLE_FRAME_HEADER_STRUCT.size  # 64 bytes

# Verified against Darwin <sys/un.h>: SOL_LOCAL = 0, LOCAL_PEERPID = 2 (0x002).
DARWIN_SOL_LOCAL = 0
DARWIN_LOCAL_PEERPID = 2
LINUX_SO_PEERCRED = getattr(socket, "SO_PEERCRED", 17)
_UCRED_STRUCT = struct.Struct("iII")  # Linux struct ucred: pid_t, uid_t, gid_t

_LIBC_GETPEEREID: Any = None


class ConsoleFrameError(RuntimeError):
    """SHM console frame handshake, credential, header, or mapping error."""


class HeldMenuCleanupError(RuntimeError):
    """The held-menu button may remain down after failed cancellation."""


MENU_DRAG_MAX_STEPS = 20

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
            self._guard.action(lambda ch=ch: self._console.key(ch))
            if delay:
                time.sleep(delay)

    def type_text_with_modifier(
        self, text: str, modifier: str, delay: float = 0.12
    ) -> None:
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


@dataclass
class ConsoleFrameSnapshot:
    header: ConsoleFrameHeader
    image: Any  # PIL.Image.Image (RGB)
    frame_hash: int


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
        raise ConsoleFrameError(f"failed to query peer credentials: {exc}") from exc
    if uid != os.geteuid():
        raise ConsoleFrameError(
            f"peer EUID mismatch: got {uid}, expected {os.geteuid()}"
        )
    if pid <= 0:
        raise ConsoleFrameError(f"invalid peer PID {pid}")
    if expected_peer_pid is not None and pid != expected_peer_pid:
        raise ConsoleFrameError(
            f"peer PID mismatch: got {pid}, expected {expected_peer_pid}"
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
        raise ConsoleFrameError(
            f"console frame session mismatch: got {header.session}, expected {expected_session}"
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
        """Negotiate ``METHOD_CONSOLE_FRAME`` (retrying while status == 0) and decode SHM."""
        if self._closed or self._listener is None:
            raise ConsoleFrameError("ConsoleFrameClient is closed")
        effective_timeout = self.timeout if timeout is None else float(timeout)
        if effective_timeout <= 0:
            raise ValueError("capture_frame timeout must be positive")
        deadline = time.monotonic() + effective_timeout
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

    Exposes frame capture (``capture``, ``capture_joined``), coordinate scaling
    (``set_guest_geometry``, ``canvas_point``), bounded input RPCs
    (``RPC_METHOD_INPUT_POINTER = 56``, ``RPC_METHOD_INPUT_BUTTON = 57``,
    ``RPC_METHOD_INPUT_KEY = 58``), relative pointer and window RPCs
    (``mouse_motion_rel``, ``mouse_rel_mode``, ``cursor_point``,
    ``get_window_frame``, ``set_window_frame``, ``set_fullscreen``), and
    ``close()`` without ever importing or starting Twisted's reactor.
    """

    joined_capture_enabled = True

    def __init__(
        self,
        rpc_client: Any,
        *,
        session_id: int = 1,
        expected_peer_pid: int | None = None,
        timeout: float = 5.0,
        owns_rpc: bool = False,
        frame_client: ConsoleFrameClient | None = None,
    ) -> None:
        if session_id <= 0:
            raise ValueError("RpcConsole session_id must be a positive integer")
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
        self._guest_geometry: tuple[int, int] | None = None
        self._canvas_size: tuple[int, int] | None = None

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

    def capture(self, path: Path | str) -> None:
        snap = self._frame_client.capture(
            self._rpc,
            path,
            session=self._session_id,
            expected_peer_pid=self._expected_peer_pid,
            timeout=self._timeout,
        )
        self._canvas_size = (snap.header.width, snap.header.height)

    def capture_joined(self, path: Path | str) -> dict[str, Any]:
        snap = self._frame_client.capture(
            self._rpc,
            path,
            session=self._session_id,
            expected_peer_pid=self._expected_peer_pid,
            timeout=self._timeout,
        )
        self._canvas_size = (snap.header.width, snap.header.height)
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

    def mouse_motion_rel(self, dx: int, dy: int) -> None:
        self._rpc.mouse_motion_rel(dx, dy)

    def mouse_rel_mode(self, enabled: bool) -> None:
        self._rpc.mouse_rel_mode(enabled)

    def cursor_point(self) -> tuple[int, int] | None:
        return self._rpc.cursor_point()

    def get_window_frame(self) -> dict[str, Any]:
        return self._rpc.get_window_frame()

    def set_window_frame(
        self, x: int, y: int, width: int, height: int, set_pos: bool = True
    ) -> None:
        self._rpc.set_window_frame(x, y, width, height, set_pos)

    def set_fullscreen(self, want: bool | int | None = None) -> None:
        self._rpc.set_fullscreen(want)

    def pointer_move(self, x: int, y: int) -> None:
        cx, cy = self.canvas_point(x, y)
        self._rpc.input_pointer(cx, cy)

    def move(self, x: int, y: int, settle: float = 0.2) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)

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

    def click(self, x: int, y: int, settle: float = 0.2) -> None:
        self.pointer_move(x, y)
        if settle:
            time.sleep(settle)
        self._rpc.input_button(0, 1)
        self._rpc.input_button(0, 0)

    def click_when_converged(self, x: int, y: int, *, settle: float = 3.0) -> None:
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
            self._drag_to(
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
            self._drag_to(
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
            self._drag_to(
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
                self._drag_to(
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
        mods, keycode = resolve_mac_key_chord(name)
        for mod in mods:
            self._rpc.input_key(mod, 1)
        try:
            self._rpc.input_key(keycode, 1)
            self._rpc.input_key(keycode, 0)
        finally:
            for mod in reversed(mods):
                self._rpc.input_key(mod, 0)

    def key_down(self, name: str) -> None:
        mods, keycode = resolve_mac_key_chord(name)
        for mod in mods:
            self._rpc.input_key(mod, 1)
        self._rpc.input_key(keycode, 1)

    def key_up(self, name: str) -> None:
        mods, keycode = resolve_mac_key_chord(name)
        self._rpc.input_key(keycode, 0)
        for mod in reversed(mods):
            self._rpc.input_key(mod, 0)

    def type_text(self, text: str, delay: float = 0.0) -> None:
        for ch in text:
            self.key(ch)
            if delay:
                time.sleep(delay)

    def type_text_with_modifier(
        self, text: str, modifier: str, delay: float = 0.12
    ) -> None:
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
