"""Minimal RFB client that speaks the QEMU Extended Key Event encoding (#789).

vncdotool is not used here on purpose. Proving that a *physical key position*
survives the wire means controlling the bytes: sending a keysym that disagrees
with the scancode is exactly what a non-US host layout does, and no ordinary
client API lets you express that disagreement.

The emulator's VNC endpoint is loopback-only and unauthenticated (a process-local
integration seam), so the handshake stays this short.
"""
from __future__ import annotations

import socket
import struct
import time

RFB_ENCODING_QEMU_EXTENDED_KEY = -258
MSG_SET_ENCODINGS = 2
MSG_KEY_EVENT = 4
MSG_QEMU_EVENT = 255

# XT set-1 codes as they travel on the wire: the low byte, with 0x80 set when
# the scancode was E0-prefixed. Named by physical place, not by character.
XT = {
    "Escape": 0x01, "Digit1": 0x02, "Digit2": 0x03, "Digit3": 0x04,
    "Minus": 0x0c, "Equal": 0x0d, "Backspace": 0x0e, "Tab": 0x0f,
    "KeyQ": 0x10, "KeyW": 0x11, "KeyE": 0x12, "KeyR": 0x13, "KeyT": 0x14,
    "KeyY": 0x15, "KeyU": 0x16, "KeyI": 0x17, "KeyO": 0x18, "KeyP": 0x19,
    "BracketLeft": 0x1a, "BracketRight": 0x1b, "Enter": 0x1c, "ControlLeft": 0x1d,
    "KeyA": 0x1e, "KeyS": 0x1f, "KeyD": 0x20, "KeyF": 0x21, "KeyG": 0x22,
    "KeyH": 0x23, "KeyJ": 0x24, "KeyK": 0x25, "KeyL": 0x26,
    "Semicolon": 0x27, "Quote": 0x28, "Backquote": 0x29,
    "ShiftLeft": 0x2a, "Backslash": 0x2b,
    "KeyZ": 0x2c, "KeyX": 0x2d, "KeyC": 0x2e, "KeyV": 0x2f, "KeyB": 0x30,
    "KeyN": 0x31, "KeyM": 0x32,
    "Comma": 0x33, "Period": 0x34, "Slash": 0x35, "ShiftRight": 0x36,
    "AltLeft": 0x38, "Space": 0x39, "CapsLock": 0x3a,
    "IntlBackslash": 0x56,
    "ControlRight": 0x80 | 0x1d, "AltRight": 0x80 | 0x38,
    "MetaLeft": 0x80 | 0x5b, "MetaRight": 0x80 | 0x5c,
    "ArrowUp": 0x80 | 0x48, "ArrowLeft": 0x80 | 0x4b,
    "ArrowRight": 0x80 | 0x4d, "ArrowDown": 0x80 | 0x50,
}


class QemuKeyClient:
    """RFB 3.8, no auth, shared. Input only — pixels are never requested."""

    def __init__(self, host: str = "127.0.0.1", port: int = 5900, timeout: float = 10.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.qemu_encoding_offered = False
        self._handshake()

    def _recv(self, n: int) -> bytes:
        buf = b""
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError(f"VNC server closed after {len(buf)} of {n} bytes")
            buf += chunk
        return buf

    def _handshake(self) -> None:
        server_version = self._recv(12)
        if not server_version.startswith(b"RFB "):
            raise ConnectionError(f"not an RFB endpoint: {server_version!r}")
        self.sock.sendall(b"RFB 003.008\n")

        count = self._recv(1)[0]
        if count == 0:
            reason_len = struct.unpack(">I", self._recv(4))[0]
            raise ConnectionError(f"VNC refused: {self._recv(reason_len)!r}")
        types = self._recv(count)
        if 1 not in types:
            raise ConnectionError(f"server requires authentication (types {list(types)})")
        self.sock.sendall(bytes([1]))
        if struct.unpack(">I", self._recv(4))[0] != 0:
            raise ConnectionError("VNC security handshake failed")

        self.sock.sendall(bytes([1]))                       # shared session
        # ServerInit: 2+2 framebuffer dimensions, then the 16-byte pixel format.
        self._recv(20)
        name_len = struct.unpack(">I", self._recv(4))[0]
        self._recv(name_len)

    def request_qemu_extension(self) -> None:
        """Ask for the pseudo-encoding, as noVNC does unconditionally."""
        encodings = [RFB_ENCODING_QEMU_EXTENDED_KEY]
        self.sock.sendall(struct.pack(">BBH", MSG_SET_ENCODINGS, 0, len(encodings))
                          + b"".join(struct.pack(">i", e) for e in encodings))
        self.qemu_encoding_offered = True
        time.sleep(0.2)     # let the server bind the extension before the first key

    def send_qemu_key(self, keysym: int, scancode: int, down: bool) -> None:
        self.sock.sendall(struct.pack(">BBHII", MSG_QEMU_EVENT, 0,
                                      1 if down else 0, keysym, scancode))

    def send_keysym(self, keysym: int, down: bool) -> None:
        """The classic KeyEvent — the path a client without the extension uses."""
        self.sock.sendall(struct.pack(">BBHI", MSG_KEY_EVENT, 1 if down else 0, 0, keysym))

    def tap_position(self, code: str, keysym: int, *, settle: float = 0.35) -> None:
        """Press and release a physical key, declaring a possibly-disagreeing keysym."""
        self.send_qemu_key(keysym, XT[code], True)
        time.sleep(settle)
        self.send_qemu_key(keysym, XT[code], False)
        time.sleep(settle)

    def tap_keysym(self, keysym: int, *, settle: float = 0.35) -> None:
        self.send_keysym(keysym, True)
        time.sleep(settle)
        self.send_keysym(keysym, False)
        time.sleep(settle)

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass
