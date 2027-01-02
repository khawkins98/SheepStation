"""Minimal C2.0 RPC client used by lifecycle gates.

The wire format is the legacy rpc_unix.cpp network-byte-order int32 protocol.
This module intentionally exposes only the void int32 call needed by system
tests; richer SheepStation RPC replies remain in its Rust client.
"""
from __future__ import annotations

import json
import math
import os
import re
import secrets
import socket
import struct
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Literal, Mapping, Sequence

from . import _rpc_schema
from ._rpc_schema import (
    CAPABILITY_TIERS,
    MAX_RPC_ARRAY_BYTES,
    MAX_RPC_STRING_BYTES,
    MAX_STRING_REPLY_BYTES,
    METHOD_AUDIO_MUTE,
    METHOD_CONSOLE_FRAME,
    METHOD_CPU_STATE_SNAPSHOT,
    METHOD_DISPLAY_RESIZE,
    METHOD_DISPLAY_SIZE,
    METHOD_DUMP_REGISTERS,
    METHOD_ERROR_ALERT,
    METHOD_EXIT,
    METHOD_EXTFS_ADD_ROOT,
    METHOD_EXTFS_LIST_ROOTS,
    METHOD_EXTFS_REMOVE_ROOT,
    METHOD_EXTFS_SAVE_TRACE,
    METHOD_FRAMESKIP,
    METHOD_GET_FALLBACKS,
    METHOD_GET_HEATMAP,
    METHOD_GET_MEDIA_CAPTURE,
    METHOD_GET_OPCODE_MIX,
    METHOD_GET_PHASE_PROFILE,
    METHOD_GET_PROFILE,
    METHOD_GET_SEAMLESS,
    METHOD_GET_SFX_CAPSULE,
    METHOD_GET_SNAPSHOT_STATUS,
    METHOD_GET_STATS,
    METHOD_GET_TIMING,
    METHOD_GET_VM_SLEEP,
    METHOD_GET_WINDOW_FRAME,
    METHOD_GUEST_AGENT_REQUEST,
    METHOD_HOST_AUDIO_QUIET,
    METHOD_INPUT_BUTTON,
    METHOD_INPUT_CURSOR_POINT,
    METHOD_INPUT_GESTURE,
    METHOD_INPUT_KEY,
    METHOD_INPUT_LOCKOUT,
    METHOD_INPUT_POINTER,
    METHOD_INPUT_TRACE_PHASE,
    METHOD_MEM_READ_JSON,
    METHOD_MEM_SEARCH,
    METHOD_MOUSE_GRAB,
    METHOD_MOUSE_MOTION_REL,
    METHOD_MOUSE_REL_MODE,
    METHOD_OPTICAL_EJECT,
    METHOD_OPTICAL_INSERT,
    METHOD_PROFILE_PHASE,
    METHOD_RAISE_WINDOW,
    METHOD_READ_MEMORY,
    METHOD_RUNTIME_PC_PROBE,
    METHOD_SAVE_SNAPSHOT,
    METHOD_SET_CPU_SPEED,
    METHOD_SET_FULLSCREEN,
    METHOD_SET_MEDIA_CAPTURE,
    METHOD_SET_PREF,
    METHOD_SET_SEAMLESS,
    METHOD_SET_VM_SLEEP,
    METHOD_SET_WINDOW_FRAME,
    METHOD_SET_WINDOW_TITLE,
    METHOD_SFX_CAPSULE_CONTROL,
    METHOD_SUBSCRIBE_EVENTS,
    METHOD_SYNC_CHROME,
    METHOD_SYNC_GUEST_NAME,
    METHOD_SYNC_GUEST_STATUS,
    METHOD_UI_SNAPSHOT,
    METHOD_VOLUME_ATTACH,
    METHOD_VOLUME_DETACH,
    METHOD_VOLUME_LIST,
    METHOD_VOLUME_WINDOW_CLOSE,
    METHOD_VOLUME_WINDOW_OPEN,
    METHOD_WARNING_ALERT,
    METHOD_WINDOW_VISIBLE,
    METHOD_YIELD_ACTIVATION,
    RPC_ERROR_CONNECTION_NULL,
    RPC_ERROR_CONNECTION_TYPE_MISMATCH,
    RPC_ERROR_ERRNO_SET,
    RPC_ERROR_GENERIC,
    RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH,
    RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN,
    RPC_ERROR_MESSAGE_TRUNCATED,
    RPC_ERROR_NO_ERROR,
    RPC_ERROR_NO_MEMORY,
    RPC_MESSAGE_ACK,
    RPC_MESSAGE_END,
    RPC_MESSAGE_FAILURE,
    RPC_MESSAGE_REPLY,
    RPC_MESSAGE_START,
    RPC_METHOD_TIERS,
    RPC_METHOD_UI_SNAPSHOT,
    RPC_READ_METHOD_SPECS,
    RPC_TYPE_ARRAY,
    RPC_TYPE_BOOLEAN,
    RPC_TYPE_CHAR,
    RPC_TYPE_INT32,
    RPC_TYPE_INVALID,
    RPC_TYPE_STRING,
    RPC_TYPE_UINT32,
)
from .console_frame import (
    ConsoleFrameClient,
    ConsoleFrameError,
    ConsoleFrameHeader,
    ConsoleFrameSnapshot,
    RpcConsole,
    peer_credentials,
)
from .uidump import SnapshotUnavailable

_LISTEN_RE = re.compile(r"^\[RPC\] C2\.0 server listening at (?P<path>/\S+)$", re.MULTILINE)
_CURSOR_POINT_RE = re.compile(r"^(-?\d+),(-?\d+)$")
MOUNT_STATES = frozenset({"mounted", "not-mounted", "cannot-measure"})


class RpcError(RuntimeError):
    """The emulator RPC endpoint was absent or returned an invalid response."""


class RpcTimeoutError(RpcError, TimeoutError):
    """An RPC exchange timed out before receiving a complete reply."""


class RpcRefusalError(RpcError):
    """The emulator refused the RPC call or returned an invalid/uncorrelated reply."""


class RpcUnavailableError(RpcRefusalError, SnapshotUnavailable):
    """An RPC read returned an explicit unavailable status (e.g. snapshotStatus='UNAVAILABLE')."""

    def __init__(
        self,
        reason: str,
        *,
        raw: dict[str, Any] | None = None,
        method: int | None = None,
    ) -> None:
        self.method = method
        SnapshotUnavailable.__init__(self, reason, raw=raw)


@dataclass(frozen=True)
class VolumeEntry:
    path: str
    drive: int
    read_only: bool
    installed: bool
    host_window: bool
    blocks: int
    mount_state: str
    volume_name: str

    @property
    def mounted(self) -> bool:
        """True only when the guest's own VCB was SEEN. ``cannot-measure`` is False
        here, so read ``mount_state`` when the difference matters."""
        return self.mount_state == "mounted"


@dataclass(frozen=True)
class VolumeList:
    driver_open: bool
    refnum: int
    window_refusals: int
    volumes: tuple[VolumeEntry, ...]

    def by_path(self, path: str) -> VolumeEntry | None:
        for entry in self.volumes:
            if entry.path == path:
                return entry
        return None

    @classmethod
    def parse(cls, payload: str) -> "VolumeList":
        try:
            raw: dict[str, Any] = json.loads(payload)
        except ValueError as exc:
            raise RpcRefusalError(f"volume list is not JSON: {payload!r}") from exc
        if not isinstance(raw, dict):
            raise RpcRefusalError(f"volume list expected JSON object: {payload!r}")
        driver_open = raw.get("driver_open")
        refnum = raw.get("refnum")
        window_refusals = raw.get("window_refusals")
        volumes_raw = raw.get("volumes")
        if type(driver_open) is not bool:
            raise RpcRefusalError(f"volume list missing 'driver_open' bool: {payload!r}")
        if type(refnum) is not int or type(window_refusals) is not int:
            raise RpcRefusalError(
                f"volume list missing integer 'refnum'/'window_refusals': {payload!r}"
            )
        if not isinstance(volumes_raw, list):
            raise RpcRefusalError(f"volume list missing 'volumes' list: {payload!r}")
        entries = []
        for item in volumes_raw:
            if not isinstance(item, dict):
                raise RpcRefusalError(f"volume list entry must be JSON object: {item!r}")
            state = item.get("mount_state")
            if state not in MOUNT_STATES:
                raise RpcRefusalError(f"volume list carries unknown mount_state {state!r}")
            entries.append(VolumeEntry(
                path=str(item.get("path", "")),
                drive=int(item.get("drive", 0)),
                read_only=bool(item.get("read_only", False)),
                installed=bool(item.get("installed", False)),
                host_window=bool(item.get("host_window", False)),
                blocks=int(item.get("blocks", 0)),
                mount_state=state,
                volume_name=str(item.get("volume_name", "")),
            ))
        return cls(
            driver_open=driver_open,
            refnum=refnum,
            window_refusals=window_refusals,
            volumes=tuple(entries),
        )


def method_capability_tier(method: int) -> str | None:
    """Return the capability tier for ``method`` from the generated schema."""
    return RPC_METHOD_TIERS.get(method)


def read_method_spec(method: int) -> dict[str, Any] | None:
    """Return the read-method contract metadata (tier, refusal, timeout) if in scope."""
    spec = RPC_READ_METHOD_SPECS.get(method)
    return dict(spec) if spec is not None else None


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

    def diagnostic_read(self, address: int, length: int, *, deadline: float) -> bytes:
        """Developer-only method 15 on an existing, exclusively used RPC stream.

        Supply an absolute monotonic deadline. The caller owns lease validation,
        address provenance and the total budget across reads. Never log the payload.
        """
        if (type(address) is not int or type(length) is not int or not 1 <= length <= 1024
                or address < 0 or address + length > 1 << 32):
            raise ValueError("diagnostic read requires a nonwrapping uint32 span of 1..1024 bytes")
        return self._diagnostic_exchange(address, length, deadline=deadline)

    def require_diagnostic_memory(self, *, deadline: float) -> None:
        """Check method 15 on a dedicated, lease-verified peer without reading guest bytes.

        The diagnostic handler returns a typed zero-length CHAR array before
        consulting guest memory. An untyped empty reply is a refusal. Release
        builds can close this connection, so never use the input stream.
        """
        self._diagnostic_exchange(0, 0, deadline=deadline)

    def _diagnostic_exchange(self, address: int, length: int, *, deadline: float) -> bytes:
        if type(deadline) not in (int, float) or not math.isfinite(deadline):
            raise ValueError("diagnostic read requires a finite monotonic deadline")

        stream = self._stream
        previous = stream.gettimeout()

        def remaining() -> float:
            budget = deadline - time.monotonic()
            if budget <= 0:
                raise RpcTimeoutError("diagnostic read deadline expired")
            return min(previous, budget) if previous is not None else budget

        def exact(count: int) -> bytes:
            # One deadline across fragments, including the final ACK. Never
            # allocate based on a length supplied by the emulator.
            data = bytearray()
            while len(data) < count:
                stream.settimeout(remaining())
                chunk = stream.recv(count - len(data))
                if not chunk:
                    raise RpcRefusalError("short diagnostic read reply")
                data.extend(chunk)
            return bytes(data)

        def word() -> int:
            return struct.unpack("!i", exact(4))[0]

        request = struct.pack("!iiiIiIi", RPC_MESSAGE_START, METHOD_READ_MEMORY,
                              RPC_TYPE_UINT32, address, RPC_TYPE_UINT32, length, RPC_MESSAGE_END)
        stream.settimeout(remaining())
        complete = False
        try:
            stream.sendall(request)
            marker = word()
            if marker == RPC_MESSAGE_FAILURE:
                raise RpcRefusalError("diagnostic read disabled or refused")
            if marker != RPC_MESSAGE_REPLY:
                raise RpcRefusalError("expected diagnostic read REPLY")
            tag = word()
            # Unmapped memory produces an empty REPLY, END, ACK on a live
            # connection. A disabled method instead terminates the peer.
            if tag == RPC_MESSAGE_END:
                if word() != RPC_MESSAGE_ACK:
                    raise RpcRefusalError("empty diagnostic read missing ACK")
                complete = True
                raise RpcUnavailableError("diagnostic read unavailable", method=METHOD_READ_MEMORY)
            if tag != RPC_TYPE_ARRAY or word() != RPC_TYPE_CHAR or word() != length:
                raise RpcRefusalError("diagnostic read expected exact CHAR array length")
            payload = exact(length)
            if word() != RPC_MESSAGE_END or word() != RPC_MESSAGE_ACK:
                raise RpcRefusalError("diagnostic read missing END or ACK")
            complete = True
            remaining()
            return payload
        except RpcError:
            raise
        except TimeoutError:
            raise RpcTimeoutError("diagnostic read timed out") from None
        except OSError:
            raise RpcError("diagnostic read transport failed") from None
        finally:
            # A partial response has no safe resynchronization marker: the
            # apparent END/ACK could itself be guest bytes.
            if complete:
                stream.settimeout(previous)
            else:
                stream.close()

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
        except (socket.timeout, TimeoutError) as exc:
            raise RpcTimeoutError(f"RPC method {method} timed out: {exc}") from exc
        except OSError as exc:
            raise RpcError(f"RPC method {method} transport failed: {exc}") from exc
        if response == RPC_MESSAGE_FAILURE:
            raise RpcRefusalError(f"RPC method {method} refused with RPC_MESSAGE_FAILURE")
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
        """Invoke ``RPC_METHOD_CONSOLE_FRAME`` (46) and return status (-1, 0, or 1).

        Capability tier: ``host_observed_readonly``.
        """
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
            if marker == RPC_MESSAGE_FAILURE:
                raise RpcRefusalError(
                    f"RPC method {METHOD_CONSOLE_FRAME} refused with RPC_MESSAGE_FAILURE"
                )
            if marker != RPC_MESSAGE_REPLY:
                raise RpcError(f"RPC method {METHOD_CONSOLE_FRAME} expected REPLY, got {marker}")
            type_tag = self._recv_i32()
            if type_tag != RPC_TYPE_INT32:
                raise RpcError(
                    f"RPC method {METHOD_CONSOLE_FRAME} expected INT32, got {type_tag}"
                )
            status = self._recv_i32()
            if status not in (-1, 0, 1):
                raise RpcRefusalError(
                    f"RPC method {METHOD_CONSOLE_FRAME} returned invalid status {status}"
                )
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
        except (socket.timeout, TimeoutError) as exc:
            raise RpcTimeoutError(
                f"RPC method {METHOD_CONSOLE_FRAME} timed out: {exc}"
            ) from exc
        except OSError as exc:
            raise RpcError(f"RPC method {METHOD_CONSOLE_FRAME} transport failed: {exc}") from exc

    def mouse_motion_rel(self, dx: int, dy: int) -> None:
        self.invoke_int32_pair(METHOD_MOUSE_MOTION_REL, int(dx), int(dy))

    def mouse_rel_mode(self, enabled: bool) -> None:
        self.invoke_int32(METHOD_MOUSE_REL_MODE, 1 if enabled else 0)

    def cursor_point(self) -> tuple[int, int] | None:
        """Read guest cursor point (``host_observed_readonly``). Returns ``None`` on ``unreadable``."""
        raw = self.invoke_get_string(METHOD_INPUT_CURSOR_POINT).strip()
        if raw == "unreadable":
            return None
        match = _CURSOR_POINT_RE.fullmatch(raw)
        if not match:
            raise RpcError(
                f"RPC method {METHOD_INPUT_CURSOR_POINT} returned invalid point {raw!r}"
            )
        return int(match.group(1)), int(match.group(2))

    def input_cursor_point(self) -> tuple[int, int]:
        """Typed read wrapper for ``METHOD_INPUT_CURSOR_POINT`` (``host_observed_readonly``).

        Raises ``RpcUnavailableError`` instead of returning ``None`` when ``unreadable``.
        """
        point = self.cursor_point()
        if point is None:
            raise RpcUnavailableError("unreadable", method=METHOD_INPUT_CURSOR_POINT)
        return point

    def get_stats(self) -> str:
        """Typed read wrapper for ``METHOD_GET_STATS`` (``host_observed_readonly``).

        Refuses empty replies explicitly so a missing read never reads as zero counters.
        """
        payload = self.invoke_get_string(METHOD_GET_STATS)
        if not payload or not payload.strip():
            raise RpcRefusalError(f"RPC method {METHOD_GET_STATS} returned empty stats")
        return payload

    def volume_list(self) -> VolumeList:
        """Typed read wrapper for ``METHOD_VOLUME_LIST`` (``host_observed_readonly``).

        Preserves ``cannot-measure`` distinct from ``not-mounted`` and fails closed on
        timeout, refusal, or unknown ``mount_state``.
        """
        payload = self.invoke_get_string(METHOD_VOLUME_LIST)
        if not payload or not payload.strip():
            raise RpcRefusalError(f"RPC method {METHOD_VOLUME_LIST} returned empty payload")
        return VolumeList.parse(payload)

    def get_vm_sleep(self) -> bool:
        """Typed read wrapper for ``METHOD_GET_VM_SLEEP`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_GET_VM_SLEEP)
        data = self._parse_json_object(METHOD_GET_VM_SLEEP, payload)
        sleeping = data.get("sleeping")
        if type(sleeping) is not bool:
            raise RpcRefusalError(
                f"RPC method {METHOD_GET_VM_SLEEP} missing 'sleeping' bool: {payload!r}"
            )
        return sleeping

    def set_vm_sleep(self, sleeping: bool, reason: str = "") -> bool:
        """Pause or resume VM execution via ``METHOD_SET_VM_SLEEP`` (``host_control``)."""
        reason_bytes = reason.encode("utf-8")
        frame = (
            struct.pack("!4i", RPC_MESSAGE_START, METHOD_SET_VM_SLEEP, RPC_TYPE_INT32, 1 if sleeping else 0)
            + struct.pack("!2i", RPC_TYPE_STRING, len(reason_bytes))
            + reason_bytes
            + struct.pack("!i", RPC_MESSAGE_END)
        )
        payload = self._invoke_string_frame(METHOD_SET_VM_SLEEP, frame)
        data = self._parse_json_object(METHOD_SET_VM_SLEEP, payload)
        if not data.get("ok"):
            raise RpcRefusalError(f"RPC method {METHOD_SET_VM_SLEEP} failed: {payload!r}")
        return bool(data.get("sleeping"))

    def get_snapshot_status(self) -> dict[str, bool]:
        """Typed read wrapper for ``METHOD_GET_SNAPSHOT_STATUS`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_GET_SNAPSHOT_STATUS)
        data = self._parse_json_object(METHOD_GET_SNAPSHOT_STATUS, payload)
        restoring = data.get("restoring")
        restore_completed = data.get("restore_completed")
        if type(restoring) is not bool or type(restore_completed) is not bool:
            raise RpcRefusalError(
                f"RPC method {METHOD_GET_SNAPSHOT_STATUS} missing boolean fields: {payload!r}"
            )
        return {"restoring": restoring, "restore_completed": restore_completed}

    def get_seamless(self) -> bool:
        """Typed read wrapper for ``METHOD_GET_SEAMLESS`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_GET_SEAMLESS)
        data = self._parse_json_object(METHOD_GET_SEAMLESS, payload)
        seamless = data.get("seamless")
        if type(seamless) is not bool:
            raise RpcRefusalError(
                f"RPC method {METHOD_GET_SEAMLESS} missing 'seamless' bool: {payload!r}"
            )
        return seamless

    def get_media_capture(self) -> dict[str, Any]:
        """Typed read wrapper for ``METHOD_GET_MEDIA_CAPTURE`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_GET_MEDIA_CAPTURE)
        data = self._parse_json_object(METHOD_GET_MEDIA_CAPTURE, payload)
        for bool_key in ("mic_enabled", "mic_active", "camera_enabled"):
            if type(data.get(bool_key)) is not bool:
                raise RpcRefusalError(
                    f"RPC method {METHOD_GET_MEDIA_CAPTURE} missing bool {bool_key!r}"
                )
        for str_key in ("mic_device", "camera_device"):
            if not isinstance(data.get(str_key), str):
                raise RpcRefusalError(
                    f"RPC method {METHOD_GET_MEDIA_CAPTURE} missing str {str_key!r}"
                )
        return data

    def extfs_list_roots(self) -> dict[str, Any]:
        """Typed read wrapper for ``METHOD_EXTFS_LIST_ROOTS`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_EXTFS_LIST_ROOTS)
        data = self._parse_json_object(METHOD_EXTFS_LIST_ROOTS, payload)
        if type(data.get("mounted")) is not bool or type(data.get("virtual_root")) is not bool:
            raise RpcRefusalError(
                f"RPC method {METHOD_EXTFS_LIST_ROOTS} missing boolean status fields"
            )
        if not isinstance(data.get("roots"), list):
            raise RpcRefusalError(
                f"RPC method {METHOD_EXTFS_LIST_ROOTS} missing 'roots' list"
            )
        return data

    def subscribe_events(self) -> None:
        """Subscribe to ConsoleEvent frames (``METHOD_SUBSCRIBE_EVENTS``, ``host_observed_readonly``)."""
        self.invoke_int32_many(METHOD_SUBSCRIBE_EVENTS, ())

    def read_event(self) -> dict[str, Any]:
        """Read one reverse-pushed ConsoleEvent JSON object from a subscribed socket."""
        payload = self._recv_reply_string(METHOD_SUBSCRIBE_EVENTS)
        data = self._parse_json_object(METHOD_SUBSCRIBE_EVENTS, payload)
        event = data.get("event")
        seq = data.get("seq")
        if not isinstance(event, str) or not event:
            raise RpcRefusalError(
                f"RPC method {METHOD_SUBSCRIBE_EVENTS} missing non-empty 'event' str: {payload!r}"
            )
        if type(seq) is not int:
            raise RpcRefusalError(
                f"RPC method {METHOD_SUBSCRIBE_EVENTS} missing integer 'seq': {payload!r}"
            )
        return data

    def _parse_json_object(self, method: int, payload: str) -> dict[str, Any]:
        if not payload or not payload.strip():
            raise RpcRefusalError(f"RPC method {method} returned empty payload")
        try:
            data = json.loads(payload)
        except ValueError as exc:
            raise RpcRefusalError(f"RPC method {method} returned invalid JSON: {exc}") from exc
        if not isinstance(data, dict):
            raise RpcRefusalError(
                f"RPC method {method} expected JSON object, got {type(data).__name__}"
            )
        return data

    def get_window_frame(self) -> dict[str, Any]:
        """Typed read wrapper for ``METHOD_GET_WINDOW_FRAME`` (``host_observed_readonly``)."""
        payload = self.invoke_get_string(METHOD_GET_WINDOW_FRAME)
        data = self._parse_json_object(METHOD_GET_WINDOW_FRAME, payload)
        for int_key in ("x", "y", "width", "height"):
            if type(data.get(int_key)) is not int:
                raise RpcRefusalError(
                    f"RPC method {METHOD_GET_WINDOW_FRAME} missing int {int_key!r}"
                )
        for bool_key in ("position_valid", "fullscreen"):
            if type(data.get(bool_key)) is not bool:
                raise RpcRefusalError(
                    f"RPC method {METHOD_GET_WINDOW_FRAME} missing bool {bool_key!r}"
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

    def input_gesture(
        self,
        plan: Mapping[str, Any] | str,
        *,
        timeout: float | None = None,
    ) -> dict[str, Any]:
        """Execute or query a bounded guest-timed native pointer gesture (METHOD_INPUT_GESTURE = 76).

        Tier: host_control. Invalid or oversized plans are rejected by the emulator
        before pressing any button. Returns the structured emulator JSON object.
        """
        if isinstance(plan, str):
            raw_json = plan
            try:
                parsed = json.loads(raw_json)
            except ValueError:
                parsed = {}
        elif isinstance(plan, Mapping):
            parsed = dict(plan)
            raw_json = json.dumps(parsed, separators=(",", ":"))
        else:
            raise TypeError(f"input_gesture plan must be a mapping or JSON string, got {type(plan).__name__}")
        wall_ms = 15000
        if isinstance(parsed, dict) and isinstance(parsed.get("wall_timeout_ms"), int):
            wall_ms = max(100, min(30000, int(parsed["wall_timeout_ms"])))
        needed_s = float(timeout) if timeout is not None else (wall_ms / 1000.0 + 3.0)
        prev_timeout = self._stream.gettimeout()
        raised_timeout = False
        if prev_timeout is not None and 0.5 <= prev_timeout < needed_s:
            self._stream.settimeout(needed_s)
            raised_timeout = True
        try:
            payload = self.invoke_optional_string_get_string(
                METHOD_INPUT_GESTURE,
                raw_json,
            )
        finally:
            if raised_timeout:
                self._stream.settimeout(prev_timeout)
        return self._parse_json_object(METHOD_INPUT_GESTURE, payload)

    def _recv_reply_string(self, method: int) -> str:
        try:
            marker = self._recv_i32()
            if marker == RPC_MESSAGE_FAILURE:
                raise RpcRefusalError(
                    f"RPC method {method} refused with RPC_MESSAGE_FAILURE"
                )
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
        except (socket.timeout, TimeoutError) as exc:
            raise RpcTimeoutError(f"RPC method {method} timed out: {exc}") from exc
        except OSError as exc:
            raise RpcError(f"RPC method {method} transport failed: {exc}") from exc

    def _invoke_string_frame(self, method: int, frame: bytes) -> str:
        """Send a pre-packed RPC frame and decode its string reply."""
        try:
            self._stream.sendall(frame)
        except (socket.timeout, TimeoutError) as exc:
            raise RpcTimeoutError(f"RPC method {method} send timed out: {exc}") from exc
        except OSError as exc:
            raise RpcError(f"RPC method {method} transport failed: {exc}") from exc
        return self._recv_reply_string(method)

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

        Capability tier: ``host_observed_readonly`` for plain snapshots, or
        ``host_initiated_guest_query`` when ``ownership='foreground-v1'`` or
        ``processes='census-v1'`` is requested.

        Preserves 0-arg wire compatibility when neither options nor ``nonce`` are
        supplied, legacy plain-nonce compatibility when only ``nonce`` is given, and
        optioned JSON requests (``ownership``, ``processes``, ``dialogText``,
        ``contractPhase``, ``backends``, ``screenshot``) when any option is set.
        Raises ``RpcUnavailableError`` when ``snapshotStatus == 'UNAVAILABLE'`` and
        ``RpcRefusalError`` on nonce mismatch or malformed payload.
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
            raise RpcRefusalError(f"RPC method {METHOD_UI_SNAPSHOT} returned empty UI snapshot")
        try:
            data = json.loads(payload)
        except ValueError as exc:
            raise RpcRefusalError(f"RPC method {METHOD_UI_SNAPSHOT} returned invalid JSON: {exc}") from exc
        if not isinstance(data, dict):
            raise RpcRefusalError(
                f"RPC method {METHOD_UI_SNAPSHOT} expected JSON object, got {type(data).__name__}"
            )
        if nonce is not None and nonce != "":
            expected_nonce = nonce.encode("utf-8")[:64].decode("utf-8", errors="ignore")
            actual_nonce = data.get("nonce")
            if actual_nonce != expected_nonce:
                raise RpcRefusalError(
                    f"RPC ui_snapshot nonce mismatch: expected {expected_nonce!r}, got {actual_nonce!r}"
                )
        if data.get("snapshotStatus") == "UNAVAILABLE":
            reason = str(data.get("snapshotReason") or "read-refused")
            raise RpcUnavailableError(reason, raw=data, method=METHOD_UI_SNAPSHOT)
        return data

    def guest_agent_request(
        self,
        verb: str,
        *,
        args: Mapping[str, Any] | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        """Send a cooperative guest-agent RPC request (METHOD_GUEST_AGENT_REQUEST = 75).

        Tier: guest-cooperative. Replies MUST NEVER be accepted as host-observed
        gate verdicts or substitutes for UI_SNAPSHOT / console-frame evidence.
        """
        if not isinstance(verb, str) or not verb:
            raise ValueError("guest_agent_request verb must be a non-empty string")
        req: dict[str, Any] = {"verb": verb}
        if nonce is not None:
            req["nonce"] = nonce
        if timeout_ms is not None:
            req["timeout_ms"] = int(timeout_ms)
        if args is not None:
            req["args"] = dict(args)
        default_ms = 10000 if verb == "run_script" else 5000
        effective_ms = min(30000, max(1, int(timeout_ms))) if timeout_ms is not None else default_ms
        # The engine waits 3 s more (NS_GA_STOP_GRACE_MS) for the guest to say it stopped.
        needed_s = effective_ms / 1000.0 + 5.0
        prev_timeout = self._stream.gettimeout()
        raised_timeout = False
        # Extend default connect()/multi-second socket timeouts to cover the host bridge wait,
        # while respecting explicit sub-0.5s caller deadlines (e.g. tight timeout tests).
        if prev_timeout is not None and 0.5 <= prev_timeout < needed_s:
            self._stream.settimeout(needed_s)
            raised_timeout = True
        try:
            payload = self.invoke_optional_string_get_string(
                METHOD_GUEST_AGENT_REQUEST,
                json.dumps(req, separators=(",", ":")),
            )
        finally:
            if raised_timeout:
                self._stream.settimeout(prev_timeout)
        return GuestAgentReply.parse(payload)

    def guest_agent_open_app(
        self,
        *,
        name: str | None = None,
        creator: str | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        args: dict[str, Any] = {"kind": "app"}
        if name is not None:
            args["name"] = name
        if creator is not None:
            args["creator"] = creator
        return self.guest_agent_request("open", args=args, nonce=nonce, timeout_ms=timeout_ms)

    def guest_agent_open_doc(
        self,
        hfs_path: str,
        *,
        app_name: str | None = None,
        app_creator: str | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        args: dict[str, Any] = {"kind": "doc", "hfs_path": hfs_path}
        if app_name is not None:
            args["app_name"] = app_name
        if app_creator is not None:
            args["app_creator"] = app_creator
        return self.guest_agent_request("open", args=args, nonce=nonce, timeout_ms=timeout_ms)

    def guest_agent_quit(
        self,
        *,
        name: str | None = None,
        creator: str | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        args: dict[str, Any] = {}
        if name is not None:
            args["name"] = name
        if creator is not None:
            args["creator"] = creator
        return self.guest_agent_request("quit", args=args, nonce=nonce, timeout_ms=timeout_ms)

    def guest_agent_activate(
        self,
        *,
        name: str | None = None,
        creator: str | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        args: dict[str, Any] = {}
        if name is not None:
            args["name"] = name
        if creator is not None:
            args["creator"] = creator
        return self.guest_agent_request("activate", args=args, nonce=nonce, timeout_ms=timeout_ms)

    def guest_agent_get_finder_selection(
        self, *, timeout_ms: int | None = None,
    ) -> "FinderSelection":
        """Explicit diagnostic only. This Apple event can perturb foreground activity."""
        nonce = secrets.token_hex(16)
        reply = self.guest_agent_request(
            "get_finder_selection", nonce=nonce, timeout_ms=timeout_ms
        )
        return FinderSelection.from_reply(reply, nonce)

    def guest_agent_list_finder_windows(
        self,
        *,
        max_windows: int | None = None,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        args: dict[str, Any] | None = (
            {"max_windows": int(max_windows)} if max_windows is not None else None
        )
        return self.guest_agent_request(
            "list_finder_windows", args=args, nonce=nonce, timeout_ms=timeout_ms
        )

    def guest_agent_run_script(
        self,
        script: str,
        *,
        nonce: str | None = None,
        timeout_ms: int | None = None,
    ) -> "GuestAgentReply":
        return self.guest_agent_request(
            "run_script",
            args={"script": script},
            nonce=nonce,
            timeout_ms=timeout_ms,
        )


GUEST_AGENT_TRUST = "guest-cooperative"
GUEST_AGENT_OUTCOMES = frozenset({
    "ok",
    "agent-absent",
    "agent-busy",
    "timeout",
    "refused",
    "guest-error",
    "stale-session",
    "interrupted",
    "cancelled",
})


@dataclass(frozen=True)
class GuestAgentReply:
    """Cooperative guest-agent reply (explicitly non-authoritative).

    Trust tier is always ``"guest-cooperative"``. Gate verdicts and UI truth
    MUST come from host-observed instruments (UI_SNAPSHOT, console frames,
    pixel buffers) and refuse this object.
    """

    ok: bool
    trust: str
    nonce: str
    outcome: str
    os_err: int | None
    result: dict[str, Any] | None
    detail: str
    cooperative_only: bool = True
    # The guest took the request / nothing of it is still running. None: the engine did not say.
    started: bool | None = None
    stopped: bool | None = None

    @classmethod
    def parse(cls, payload: str) -> "GuestAgentReply":
        if not payload or not payload.strip():
            raise RpcRefusalError(
                f"RPC method {METHOD_GUEST_AGENT_REQUEST} returned empty guest-agent reply"
            )
        try:
            data = json.loads(payload)
        except ValueError as exc:
            raise RpcRefusalError(
                f"RPC method {METHOD_GUEST_AGENT_REQUEST} returned invalid JSON: {exc}"
            ) from exc
        if not isinstance(data, dict):
            raise RpcRefusalError(
                f"RPC method {METHOD_GUEST_AGENT_REQUEST} expected JSON object, got {type(data).__name__}"
            )
        trust = data.get("trust")
        if trust != GUEST_AGENT_TRUST:
            raise RpcRefusalError(
                f"RPC guest_agent_request unexpected trust tier {trust!r} (expected {GUEST_AGENT_TRUST!r})"
            )
        outcome = data.get("outcome")
        if not isinstance(outcome, str) or outcome not in GUEST_AGENT_OUTCOMES:
            raise RpcRefusalError(
                f"RPC guest_agent_request invalid outcome {outcome!r}"
            )
        ok = data.get("ok")
        if not isinstance(ok, bool):
            raise RpcRefusalError("RPC guest_agent_request missing bool 'ok'")
        os_err = data.get("os_err")
        if os_err is not None and (isinstance(os_err, bool) or not isinstance(os_err, int)):
            raise RpcRefusalError(f"RPC guest_agent_request invalid os_err {os_err!r}")
        result = data.get("result")
        if result is not None and not isinstance(result, dict):
            raise RpcRefusalError(
                f"RPC guest_agent_request invalid result type {type(result).__name__}"
            )
        nonce = data.get("nonce", "")
        if not isinstance(nonce, str):
            raise RpcRefusalError("RPC guest_agent_request invalid 'nonce'")
        detail = data.get("detail", "")
        if not isinstance(detail, str):
            raise RpcRefusalError("RPC guest_agent_request invalid 'detail'")
        for key in ("started", "stopped"):
            if data.get(key) is not None and not isinstance(data[key], bool):
                raise RpcRefusalError(f"RPC guest_agent_request invalid {key!r}")
        return cls(
            started=data.get("started"),
            stopped=data.get("stopped"),
            ok=ok,
            trust=trust,
            nonce=nonce,
            outcome=outcome,
            os_err=os_err,
            result=result,
            detail=detail,
            cooperative_only=True,
        )

    def as_host_verdict(self) -> Any:
        """Always refuses: cooperative agent output is never a gate verdict."""
        raise RpcRefusalError(
            "GuestAgentReply is trust='guest-cooperative' and cannot be used as a gate verdict"
        )


@dataclass(frozen=True)
class FinderSelectionItem:
    """FSSpec identity scoped to this mount. No window or focus implication."""

    v_ref_num: int
    parent_id: int
    name: str
    trust: str = GUEST_AGENT_TRUST


@dataclass(frozen=True)
class FinderSelection:
    """A cooperative sample. Only status == "empty" means a complete empty list."""

    status: Literal["complete", "empty", "partial", "error", "unavailable"]
    items: tuple[FinderSelectionItem, ...] | None
    outcome: str
    os_err: int | None
    detail: str
    trust: str = GUEST_AGENT_TRUST

    @classmethod
    def from_reply(cls, reply: GuestAgentReply, nonce: str) -> "FinderSelection":
        if (not nonce or reply.nonce != nonce or reply.trust != GUEST_AGENT_TRUST
                or reply.ok != (reply.outcome == "ok")):
            raise RpcRefusalError("invalid or stale Finder selection reply")
        if not reply.ok:
            return cls("error" if reply.outcome == "guest-error" else "unavailable",
                       None, reply.outcome, reply.os_err, reply.detail)

        data = reply.result
        if (reply.os_err != 0 or data is None
                or data.keys() != {"selection", "count", "truncated"}
                or type(data["count"]) is not int or type(data["truncated"]) is not bool
                or not isinstance(data["selection"], list)
                or not 0 <= data["count"] == len(data["selection"]) <= 32):
            raise RpcRefusalError("invalid Finder selection metadata")
        items = []
        size = 8
        for row in data["selection"]:
            if not isinstance(row, dict) or row.keys() != {"vRefNum", "parID", "name"}:
                raise RpcRefusalError("invalid Finder selection fields")
            volume, parent, name = row["vRefNum"], row["parID"], row["name"]
            if (type(volume) is not int or not -32768 <= volume <= 32767
                    or type(parent) is not int or not -(2**31) <= parent < 2**31
                    or not isinstance(name, str) or not 1 <= len(name) <= 63):
                raise RpcRefusalError("invalid Finder selection identity")
            # Each MacRoman character occupies one byte in the original GARP packet.
            size += 7 + len(name)
            if size > 2048:
                raise RpcRefusalError("oversized Finder selection")
            items.append(FinderSelectionItem(volume, parent, name))
        return cls("partial" if data["truncated"] else "complete" if items else "empty",
                   tuple(items), reply.outcome, reply.os_err, reply.detail)


def require_host_observed_verdict(evidence: Any, *, caller: str = "gate verdict") -> Any:
    """Refuse cooperative guest-agent evidence passed into a host verdict helper."""
    if isinstance(evidence, (GuestAgentReply, FinderSelection, FinderSelectionItem)):
        raise RpcRefusalError(
            f"{caller} refused {type(evidence).__name__} (trust='guest-cooperative')"
        )
    if isinstance(evidence, Mapping) and evidence.get("trust") == GUEST_AGENT_TRUST:
        raise RpcRefusalError(
            f"{caller} refused cooperative payload with trust='guest-cooperative'"
        )
    return evidence


def socket_path_from_log(text: str) -> Path | None:
    """Return the endpoint announced by this exact emulator run's boot log."""
    match = _LISTEN_RE.search(text)
    return Path(match.group("path")) if match else None


def rpc_save_snapshot(
    client: RpcClient, output_dir: Path | str, clock_policy_mode: int = 1
) -> dict[str, Any]:
    """Invoke ``METHOD_SAVE_SNAPSHOT`` (65) on a connected C2.0 RPC socket."""
    encoded = os.fspath(output_dir).encode("utf-8")
    frame = (
        struct.pack("!2i", RPC_MESSAGE_START, METHOD_SAVE_SNAPSHOT)
        + struct.pack("!2i", RPC_TYPE_STRING, len(encoded))
        + encoded
        + struct.pack("!2i", RPC_TYPE_INT32, int(clock_policy_mode))
        + struct.pack("!i", RPC_MESSAGE_END)
    )
    prev_timeout = client._stream.gettimeout()
    client._stream.settimeout(90.0)
    try:
        raw = client._invoke_string_frame(METHOD_SAVE_SNAPSHOT, frame)
    finally:
        client._stream.settimeout(prev_timeout)
    return client._parse_json_object(METHOD_SAVE_SNAPSHOT, raw)
