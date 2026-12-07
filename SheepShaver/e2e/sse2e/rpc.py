"""Minimal C2.0 RPC client used by lifecycle gates.

The wire format is the legacy rpc_unix.cpp network-byte-order int32 protocol.
This module intentionally exposes only the void int32 call needed by system
tests; richer SheepStation RPC replies remain in its Rust client.
"""
from __future__ import annotations

import json
import os
import re
import socket
import struct
import time
from pathlib import Path
from typing import Any, Sequence

from .console_frame import (
    ConsoleFrameClient,
    ConsoleFrameError,
    ConsoleFrameHeader,
    ConsoleFrameSnapshot,
    RpcConsole,
    peer_credentials,
)


RPC_MESSAGE_START = -3000
RPC_MESSAGE_END = -3001
RPC_MESSAGE_ACK = -3002
RPC_MESSAGE_REPLY = -3003
RPC_TYPE_INT32 = -2002
RPC_TYPE_UINT32 = -2003
RPC_TYPE_STRING = -2004

METHOD_MOUSE_GRAB = 13
METHOD_GET_STATS = 14
METHOD_UI_SNAPSHOT = 17
RPC_METHOD_UI_SNAPSHOT = METHOD_UI_SNAPSHOT
METHOD_CPU_STATE_SNAPSHOT = 44
METHOD_PROFILE_PHASE = 25
METHOD_GET_PHASE_PROFILE = 26
METHOD_SFX_CAPSULE_CONTROL = 31
METHOD_GET_SFX_CAPSULE = 32
METHOD_MOUSE_MOTION_REL = 38
METHOD_MOUSE_REL_MODE = 39
METHOD_INPUT_CURSOR_POINT = 41
# #1041: host-injected mute/unmute at the audio_set_main_mute() HLE seam --
# NOT a guest control-panel click. See rpc.h's RPC_METHOD_AUDIO_MUTE comment
# for the exact claim boundary.
METHOD_AUDIO_MUTE = 42
METHOD_CONSOLE_FRAME = 46
METHOD_GET_WINDOW_FRAME = 51
METHOD_SET_WINDOW_FRAME = 52
METHOD_SET_FULLSCREEN = 53
METHOD_INPUT_POINTER = 56
METHOD_INPUT_BUTTON = 57
METHOD_INPUT_KEY = 58
MAX_STRING_REPLY_BYTES = 64 * 1024 * 1024
_LISTEN_RE = re.compile(r"^\[RPC\] C2\.0 server listening at (?P<path>/\S+)$", re.MULTILINE)
_CURSOR_POINT_RE = re.compile(r"^(-?\d+),(-?\d+)$")


class RpcError(RuntimeError):
    """The emulator RPC endpoint was absent or returned an invalid response."""


class RpcClient:
    def __init__(self, stream: socket.socket):
        self._stream = stream

    @classmethod
    def connect(cls, path: Path, timeout: float = 5.0) -> "RpcClient":
        deadline = time.monotonic() + timeout
        last_error: OSError | None = None
        while time.monotonic() < deadline:
            try:
                stream = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                stream.settimeout(min(2.0, max(0.1, deadline - time.monotonic())))
                try:
                    stream.connect(str(path))
                except OSError:
                    stream.close()
                    raise
                return cls(stream)
            except OSError as exc:
                last_error = exc
            time.sleep(0.05)
        detail = f": {last_error}" if last_error else ""
        raise RpcError(f"RPC connect timed out at {path}{detail}")

    def close(self) -> None:
        self._stream.close()

    def __enter__(self) -> "RpcClient":
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()

    def _recv_i32(self) -> int:
        chunks = bytearray()
        while len(chunks) < 4:
            chunk = self._stream.recv(4 - len(chunks))
            if not chunk:
                raise RpcError("RPC peer closed before ACK")
            chunks.extend(chunk)
        return struct.unpack("!i", chunks)[0]

    def _recv_exact(self, size: int) -> bytes:
        chunks = bytearray()
        while len(chunks) < size:
            chunk = self._stream.recv(size - len(chunks))
            if not chunk:
                raise RpcError(f"RPC peer closed with {size - len(chunks)} bytes outstanding")
            chunks.extend(chunk)
        return bytes(chunks)

    def invoke_int32_many(self, method: int, values: Sequence[int]) -> None:
        """Send zero or more ``RPC_TYPE_INT32`` arguments and await ``RPC_MESSAGE_ACK``."""
        parts = [struct.pack("!2i", RPC_MESSAGE_START, method)]
        for value in values:
            parts.append(struct.pack("!2i", RPC_TYPE_INT32, int(value)))
        parts.append(struct.pack("!i", RPC_MESSAGE_END))
        frame = b"".join(parts)
        try:
            self._stream.sendall(frame)
            response = self._recv_i32()
        except OSError as exc:
            raise RpcError(f"RPC method {method} transport failed: {exc}") from exc
        if response != RPC_MESSAGE_ACK:
            raise RpcError(f"RPC method {method} expected ACK, got {response}")

    def invoke_int32(self, method: int, value: int) -> None:
        self.invoke_int32_many(method, (value,))

    def invoke_int32_pair(self, method: int, first: int, second: int) -> None:
        """Two int32 args. Used by RPC_METHOD_MOUSE_MOTION_REL (dx, dy) -- see #1128.

        The wire format repeats a (type, value) pair per argument, matching what
        rpc_method_get_args() consumes on the emulator side.
        """
        self.invoke_int32_many(method, (first, second))

    def peer_pid(self) -> int:
        """Return and verify the peer PID + EUID on this Unix-domain RPC socket."""
        try:
            uid, pid = peer_credentials(self._stream)
        except (OSError, ConsoleFrameError) as exc:
            raise RpcError(f"failed to query RPC peer PID: {exc}") from exc
        if uid != os.geteuid():
            raise RpcError(
                f"RPC peer EUID mismatch: got {uid}, expected {os.geteuid()}"
            )
        if pid <= 0:
            raise RpcError(f"RPC peer PID invalid: {pid}")
        return pid

    def invoke_console_frame(self, session: int, socket_path: Path | str) -> int:
        """Invoke ``RPC_METHOD_CONSOLE_FRAME`` (46) and return status (-1, 0, or 1)."""
        if not isinstance(session, int) or isinstance(session, bool) or not (0 <= session <= 0xFFFFFFFF):
            raise ValueError(f"session must be uint32, got {session!r}")
        encoded_path = os.fspath(socket_path).encode("utf-8")
        frame = (
            struct.pack(
                "!3iI2i",
                RPC_MESSAGE_START,
                METHOD_CONSOLE_FRAME,
                RPC_TYPE_UINT32,
                session,
                RPC_TYPE_STRING,
                len(encoded_path),
            )
            + encoded_path
            + struct.pack("!i", RPC_MESSAGE_END)
        )
        try:
            self._stream.sendall(frame)
            marker = self._recv_i32()
            if marker != RPC_MESSAGE_REPLY:
                raise RpcError(f"RPC method {METHOD_CONSOLE_FRAME} expected REPLY, got {marker}")
            type_tag = self._recv_i32()
            if type_tag != RPC_TYPE_INT32:
                raise RpcError(
                    f"RPC method {METHOD_CONSOLE_FRAME} expected INT32, got {type_tag}"
                )
            status = self._recv_i32()
            end_marker = self._recv_i32()
            if end_marker != RPC_MESSAGE_END:
                raise RpcError(
                    f"RPC method {METHOD_CONSOLE_FRAME} reply omitted END (got {end_marker})"
                )
            ack_marker = self._recv_i32()
            if ack_marker != RPC_MESSAGE_ACK:
                raise RpcError(
                    f"RPC method {METHOD_CONSOLE_FRAME} reply omitted ACK (got {ack_marker})"
                )
            return status
        except OSError as exc:
            raise RpcError(f"RPC method {METHOD_CONSOLE_FRAME} transport failed: {exc}") from exc

    def mouse_motion_rel(self, dx: int, dy: int) -> None:
        self.invoke_int32_pair(METHOD_MOUSE_MOTION_REL, int(dx), int(dy))

    def mouse_rel_mode(self, enabled: bool) -> None:
        self.invoke_int32(METHOD_MOUSE_REL_MODE, 1 if enabled else 0)

    def cursor_point(self) -> tuple[int, int] | None:
        raw = self.invoke_get_string(METHOD_INPUT_CURSOR_POINT).strip()
        if raw == "unreadable":
            return None
        match = _CURSOR_POINT_RE.fullmatch(raw)
        if not match:
            raise RpcError(
                f"RPC method {METHOD_INPUT_CURSOR_POINT} returned invalid point {raw!r}"
            )
        return int(match.group(1)), int(match.group(2))

    def get_window_frame(self) -> dict[str, Any]:
        payload = self.invoke_get_string(METHOD_GET_WINDOW_FRAME)
        if not payload or not payload.strip():
            raise RpcError(f"RPC method {METHOD_GET_WINDOW_FRAME} returned empty payload")
        try:
            data = json.loads(payload)
        except ValueError as exc:
            raise RpcError(
                f"RPC method {METHOD_GET_WINDOW_FRAME} returned invalid JSON: {exc}"
            ) from exc
        if not isinstance(data, dict):
            raise RpcError(
                f"RPC method {METHOD_GET_WINDOW_FRAME} expected JSON object, got {type(data).__name__}"
            )
        return data

    def set_window_frame(
        self, x: int, y: int, width: int, height: int, set_pos: bool = True
    ) -> None:
        self.invoke_int32_many(
            METHOD_SET_WINDOW_FRAME,
            (int(x), int(y), int(width), int(height), 1 if set_pos else 0),
        )

    def set_fullscreen(self, want: bool | int | None = None) -> None:
        if want is None:
            arg = -1
        elif isinstance(want, bool):
            arg = 1 if want else 0
        elif isinstance(want, int) and want in (-1, 0, 1):
            arg = want
        else:
            raise ValueError(
                f"set_fullscreen expected None, bool, or -1/0/1; got {want!r}"
            )
        self.invoke_int32(METHOD_SET_FULLSCREEN, arg)

    def input_pointer(self, x: int, y: int) -> None:
        ix = int(x)
        iy = int(y)
        if not (0 <= ix <= 4096 and 0 <= iy <= 4096):
            raise ValueError(f"input_pointer coordinates out of 0..4096 range: ({ix}, {iy})")
        self.invoke_int32_pair(METHOD_INPUT_POINTER, ix, iy)

    def input_button(self, button: int, down: bool | int) -> None:
        ib = int(button)
        if not (0 <= ib <= 2):
            raise ValueError(f"input_button expected 0..2, got {button!r}")
        self.invoke_int32_pair(METHOD_INPUT_BUTTON, ib, 1 if down else 0)

    def input_key(self, mac_keycode: int, down: bool | int) -> None:
        code = int(mac_keycode)
        if not (0 <= code <= 0x7F):
            raise ValueError(f"input_key expected Mac ADB keycode 0..0x7f, got {mac_keycode!r}")
        self.invoke_int32_pair(METHOD_INPUT_KEY, code, 1 if down else 0)

    def _invoke_string_frame(self, method: int, frame: bytes) -> str:
        """Send a pre-packed RPC frame and decode its string reply."""
        try:
            self._stream.sendall(frame)
            marker = self._recv_i32()
            if marker == RPC_MESSAGE_ACK:
                return ""
            if marker != RPC_MESSAGE_REPLY:
                raise RpcError(f"RPC method {method} expected REPLY, got {marker}")
            type_tag = self._recv_i32()
            if type_tag != RPC_TYPE_STRING:
                raise RpcError(f"RPC method {method} expected STRING, got {type_tag}")
            length = self._recv_i32()
            if length < 0 or length > MAX_STRING_REPLY_BYTES:
                raise RpcError(f"RPC method {method} returned invalid string length {length}")
            payload = self._recv_exact(length)
            if self._recv_i32() != RPC_MESSAGE_END:
                raise RpcError(f"RPC method {method} reply omitted END")
            if self._recv_i32() != RPC_MESSAGE_ACK:
                raise RpcError(f"RPC method {method} reply omitted ACK")
            return payload.decode("utf-8", errors="replace")
        except OSError as exc:
            raise RpcError(f"RPC method {method} transport failed: {exc}") from exc

    def invoke_get_string(self, method: int) -> str:
        """Invoke a no-argument method and decode its legacy string reply."""
        frame = struct.pack("!3i", RPC_MESSAGE_START, method, RPC_MESSAGE_END)
        return self._invoke_string_frame(method, frame)

    def invoke_optional_string_get_string(self, method: int, arg: str | None = None) -> str:
        """Invoke a method taking 0 args (``arg=None``) or 1 string arg and return its string reply."""
        if arg is None:
            return self.invoke_get_string(method)
        if not isinstance(arg, str):
            raise TypeError(f"RPC string argument must be str or None, got {type(arg).__name__}")
        encoded = arg.encode("utf-8")
        frame = (
            struct.pack("!2i", RPC_MESSAGE_START, method)
            + struct.pack("!2i", RPC_TYPE_STRING, len(encoded))
            + encoded
            + struct.pack("!i", RPC_MESSAGE_END)
        )
        return self._invoke_string_frame(method, frame)

    def ui_snapshot(
        self,
        nonce: str | None = None,
        *,
        ownership: str | None = None,
        processes: str | None = None,
        dialog_text: str | None = None,
        contract_phase: str | None = None,
        backends: list[str] | tuple[str, ...] | None = None,
        screenshot: bool | None = None,
    ) -> dict[str, Any]:
        """Call ``RPC_METHOD_UI_SNAPSHOT`` (id=17) and parse its JSON object reply.

        Preserves 0-arg wire compatibility when neither options nor ``nonce`` are
        supplied, legacy plain-nonce compatibility when only ``nonce`` is given, and
        optioned JSON requests (``ownership``, ``processes``, ``dialogText``,
        ``contractPhase``, ``backends``, ``screenshot``) when any option is set.
        """
        has_options = any(
            opt is not None
            for opt in (
                ownership,
                processes,
                dialog_text,
                contract_phase,
                backends,
                screenshot,
            )
        )
        if has_options:
            if processes is not None and ownership is not None:
                raise ValueError(
                    "processes and ownership cannot be requested in the same ui_snapshot call"
                )
            if (dialog_text is not None or contract_phase is not None) and ownership is None:
                raise ValueError("dialog_text and contract_phase require ownership")
            req: dict[str, Any] = {}
            if nonce is not None and nonce != "":
                if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", nonce):
                    raise ValueError(f"invalid optioned ui_snapshot nonce {nonce!r}")
                req["nonce"] = nonce
            if processes is not None:
                req["processes"] = processes
            if ownership is not None:
                req["ownership"] = ownership
            if dialog_text is not None:
                req["dialogText"] = dialog_text
            if contract_phase is not None:
                req["contractPhase"] = contract_phase
            if backends is not None:
                req["backends"] = list(backends)
            if screenshot is not None:
                req["screenshot"] = bool(screenshot)
            arg: str | None = json.dumps(req, separators=(",", ":"))
        else:
            arg = nonce
        payload = self.invoke_optional_string_get_string(METHOD_UI_SNAPSHOT, arg)
        if not payload or not payload.strip():
            raise RpcError(f"RPC method {METHOD_UI_SNAPSHOT} returned empty UI snapshot")
        try:
            data = json.loads(payload)
        except ValueError as exc:
            raise RpcError(f"RPC method {METHOD_UI_SNAPSHOT} returned invalid JSON: {exc}") from exc
        if not isinstance(data, dict):
            raise RpcError(
                f"RPC method {METHOD_UI_SNAPSHOT} expected JSON object, got {type(data).__name__}"
            )
        if nonce is not None and nonce != "":
            expected_nonce = nonce.encode("utf-8")[:64].decode("utf-8", errors="ignore")
            actual_nonce = data.get("nonce")
            if actual_nonce != expected_nonce:
                raise RpcError(
                    f"RPC ui_snapshot nonce mismatch: expected {expected_nonce!r}, got {actual_nonce!r}"
                )
        return data


def socket_path_from_log(text: str) -> Path | None:
    """Return the endpoint announced by this exact emulator run's boot log."""
    match = _LISTEN_RE.search(text)
    return Path(match.group("path")) if match else None
