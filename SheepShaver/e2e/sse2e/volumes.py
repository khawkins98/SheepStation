"""#1012 writable-volume RPC client and the outcome vocabulary it speaks.

The emulator exposes five verbs (shared/Unix/rpc.h): attach, detach, open a host
write window, close it, and list. Each answers with ONE JSON object carrying a
machine-readable ``outcome`` plus a ready-made human sentence.

WHY THE OUTCOME MATTERS MORE THAN ``ok``. ``refused-busy`` is not a failure of
the feature: it means an application inside Mac OS holds a file open on the
volume, ``PBUnmountVol`` answered -47 (fBsyErr), and the host write was refused
rather than forced. Forcing it is the measured corruption path -- 141 structural
violations from a single 4 KB guest file create. Any consumer that folds
``refused-busy`` into a generic error has lost the one distinction the boundary
is about.

MOUNT STATE IS THREE-VALUED. ``list`` reports ``mounted`` / ``not-mounted`` /
``cannot-measure``. The third is not a synonym for the second: it means the
guest's VCB queue head could not be read at all. Treating it as "not mounted"
would report a working volume as broken.
"""
from __future__ import annotations

import json
import itertools
import re
import socket
import struct
from dataclasses import dataclass
from typing import Any

from .rpc import (
    RPC_MESSAGE_ACK,
    RPC_MESSAGE_END,
    RPC_MESSAGE_REPLY,
    RPC_MESSAGE_START,
    RPC_TYPE_INT32,
    RPC_TYPE_STRING,
    RpcClient,
    RpcError,
)

# The SHIPPED runtime optical insert (#513), not part of the #1012 surface. It is
# here because #1012's disc-coexistence criterion has to put a disc in the drive
# of an ALREADY-BOOTED guest -- which is what the product does (PR #1003's
# Software Library) -- rather than hand one to the ROM at launch, where it tries
# to boot from it.
METHOD_OPTICAL_INSERT = 27
METHOD_OPTICAL_EJECT = 28

METHOD_VOLUME_ATTACH = 33
METHOD_VOLUME_DETACH = 34
METHOD_VOLUME_WINDOW_OPEN = 35
METHOD_VOLUME_WINDOW_CLOSE = 36
METHOD_VOLUME_LIST = 37

# The emulator's NsVolumeOutcomeName() vocabulary, mirrored so a typo in a test
# is a NameError rather than a silently-never-true comparison.
OUTCOME_OK = "ok"
OUTCOME_ALREADY = "already"
OUTCOME_NOT_ATTACHED = "not-attached"
OUTCOME_OPEN_FAILED = "open-failed"
OUTCOME_BAD_PATH = "bad-path"
OUTCOME_NOT_INSTALLED = "driver-not-installed"
OUTCOME_BUSY = "refused-busy"
OUTCOME_UNMOUNT_FAILED = "unmount-failed"
OUTCOME_NO_DRIVE = "no-drive"
OUTCOME_WINDOW_NOT_OPEN = "window-not-open"
OUTCOME_TIMEOUT = "timeout"
OUTCOME_QUEUE_FULL = "queue-full"

ALL_OUTCOMES = frozenset({
    OUTCOME_OK, OUTCOME_ALREADY, OUTCOME_NOT_ATTACHED, OUTCOME_OPEN_FAILED,
    OUTCOME_BAD_PATH, OUTCOME_NOT_INSTALLED, OUTCOME_BUSY, OUTCOME_UNMOUNT_FAILED,
    OUTCOME_NO_DRIVE, OUTCOME_WINDOW_NOT_OPEN, OUTCOME_TIMEOUT, OUTCOME_QUEUE_FULL,
})

MOUNT_STATES = frozenset({"mounted", "not-mounted", "cannot-measure"})

FBSY_ERR = -47      # B1: a file is open on the volume

LOSS_NOT_SERVICED = "not-serviced"
LOSS_SERVICED_NO_FRAME = "serviced-without-framed-reply"
LOSS_REPLY_LOST = "reply-lost-after-service"
LOSS_INCONCLUSIVE = "inconclusive"

NS_VOL_SLOTS = 4

_LIFECYCLE_RE = re.compile(
    r"\[DISK-VOL-RPC\] request=(?P<request>\d+)(?=\s)(?P<tail>[^\n]*)")

_REQUEST_IDS = itertools.count(1)


def classify_lifecycle(log_text: str, request_id: int, client_complete: bool) -> str:
    """Classify one retained request without turning missing evidence into success."""
    # JSON booleans compare equal to 0/1 in Python, and numeric-looking values can
    # otherwise select real log lines. Evidence identity must match the emulator's
    # positive int32 request contract exactly or the lifecycle is unmeasured.
    if type(request_id) is not int or request_id <= 0:
        return LOSS_INCONCLUSIVE
    phases: list[dict[str, Any]] = []
    for match in _LIFECYCLE_RE.finditer(log_text):
        if int(match.group("request")) == request_id:
            tail = match.group("tail")
            phase_match = re.search(r"\bphase=([a-z-]+)", tail)
            if phase_match is None:
                continue
            values = dict(re.findall(
                r"\b(slot|enqueue_idle|dequeue_idle|ready|done|abandoned|rc|outcome)="
                r"([a-z-]+|-?\d+)(?=\s|$)", tail))
            phases.append({"phase": phase_match.group(1), **values})
    names = [event["phase"] for event in phases]
    if not names or names[0] != "enqueued" or len(names) != len(set(names)):
        return LOSS_INCONCLUSIVE
    lifecycle = [event for event in phases if event["phase"] not in {"frame-ready", "frame-send"}]
    required = {"slot", "enqueue_idle", "dequeue_idle", "ready", "done", "abandoned"}
    if any(not required.issubset(event) for event in lifecycle):
        return LOSS_INCONCLUSIVE
    slots = {event["slot"] for event in lifecycle}
    enqueue = {event["enqueue_idle"] for event in lifecycle}
    if len(slots) != 1 or len(enqueue) != 1:
        return LOSS_INCONCLUSIVE
    slot = next(iter(slots))
    if not slot.isdigit() or not 0 <= int(slot) < NS_VOL_SLOTS:
        return LOSS_INCONCLUSIVE
    enq = lifecycle[0]
    if (int(enq["enqueue_idle"]) < 0 or int(enq["dequeue_idle"]) != 0
            or (enq["ready"], enq["done"], enq["abandoned"]) != ("1", "0", "0")):
        return LOSS_INCONCLUSIVE
    if "cancelled-before-service" in names:
        cancelled = lifecycle[1] if len(lifecycle) > 1 else {}
        return (LOSS_NOT_SERVICED if names == ["enqueued", "cancelled-before-service"]
                and cancelled.get("dequeue_idle") == "0"
                and (cancelled.get("ready"), cancelled.get("done"),
                     cancelled.get("abandoned")) == ("0", "0", "0")
                else LOSS_INCONCLUSIVE)
    if len(lifecycle) < 3 or lifecycle[1]["phase"] != "idle-owned":
        return LOSS_INCONCLUSIVE
    owned = lifecycle[1]
    dequeue = int(owned["dequeue_idle"])
    if (dequeue <= int(enq["enqueue_idle"])
            or (owned["ready"], owned["done"], owned["abandoned"]) != ("0", "0", "0")):
        return LOSS_INCONCLUSIVE
    if any(int(event["dequeue_idle"]) != dequeue for event in lifecycle[1:]):
        return LOSS_INCONCLUSIVE
    abandoned = "caller-abandoned-owned" in names
    expected_lifecycle = (["enqueued", "idle-owned", "caller-abandoned-owned", "completed", "late-cleanup"]
                          if abandoned else ["enqueued", "idle-owned", "completed", "caller-cleanup"])
    if [event["phase"] for event in lifecycle] != expected_lifecycle:
        return LOSS_INCONCLUSIVE
    expected_states = ([('0', '0', '1'), ('0', '1', '1'), ('0', '1', '1')]
                       if abandoned else [('0', '1', '0'), ('0', '1', '0')])
    if [(e["ready"], e["done"], e["abandoned"]) for e in lifecycle[2:]] != expected_states:
        return LOSS_INCONCLUSIVE
    framed = [event.get("outcome") for event in phases if event["phase"] == "frame-ready"]
    sends = [int(event["rc"]) if "rc" in event else None
             for event in phases if event["phase"] == "frame-send"]
    if framed or sends:
        if names[-2:] != ["frame-ready", "frame-send"]:
            return LOSS_INCONCLUSIVE
    if framed != [OUTCOME_ALREADY] or sends != [0]:
        return LOSS_SERVICED_NO_FRAME
    return "none" if client_complete else LOSS_REPLY_LOST


def latest_request_id(log_text: str) -> int | None:
    ids = [int(match.group("request")) for match in _LIFECYCLE_RE.finditer(log_text)]
    return max(ids) if ids else None


@dataclass(frozen=True)
class VolumeStatus:
    """One reply from attach / detach / window-open / window-close."""
    ok: bool
    outcome: str
    path: str
    drive: int
    os_err: int
    was_mounted: bool
    blocks: int
    volume_name: str
    elapsed_ms: int
    error: str
    request_id: int
    mailbox_slot: int
    enqueue_idle: int
    dequeue_idle: int
    mailbox_completed: bool
    mailbox_cleaned: bool
    loss_boundary: str

    @property
    def busy(self) -> bool:
        """B1 fired: the host write was refused because a file is open."""
        return self.outcome == OUTCOME_BUSY

    @classmethod
    def parse(cls, payload: str) -> "VolumeStatus":
        try:
            raw: dict[str, Any] = json.loads(payload)
        except ValueError as exc:
            raise RpcError(f"volume reply is not JSON: {payload!r}") from exc
        outcome = str(raw.get("outcome", ""))
        if outcome not in ALL_OUTCOMES:
            raise RpcError(
                f"volume reply carries unknown outcome {outcome!r}; the emulator and "
                "this client disagree about the contract")
        return cls(
            ok=bool(raw.get("ok", False)),
            outcome=outcome,
            path=str(raw.get("path", "")),
            drive=int(raw.get("drive", 0)),
            os_err=int(raw.get("os_err", 0)),
            was_mounted=bool(raw.get("was_mounted", False)),
            blocks=int(raw.get("blocks", 0)),
            volume_name=str(raw.get("volume_name", "")),
            elapsed_ms=int(raw.get("elapsed_ms", 0)),
            error=str(raw.get("error", "")),
            request_id=int(raw.get("request_id", 0)),
            mailbox_slot=int(raw.get("mailbox_slot", -1)),
            enqueue_idle=int(raw.get("enqueue_idle", 0)),
            dequeue_idle=int(raw.get("dequeue_idle", 0)),
            mailbox_completed=bool(raw.get("mailbox_completed", False)),
            mailbox_cleaned=bool(raw.get("mailbox_cleaned", False)),
            loss_boundary=str(raw.get("loss_boundary", "none")),
        )

    def describe(self) -> str:
        return (f"{self.outcome} path={self.path!r} drive={self.drive} "
                f"os_err={self.os_err} was_mounted={self.was_mounted} "
                f"name={self.volume_name!r} elapsed_ms={self.elapsed_ms}")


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
        """True only when the guest's own VCB was SEEN. `cannot-measure` is False
        here, so read `mount_state` when the difference matters."""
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
            raise RpcError(f"volume list is not JSON: {payload!r}") from exc
        entries = []
        for item in raw.get("volumes", ()):
            state = str(item.get("mount_state", ""))
            if state not in MOUNT_STATES:
                raise RpcError(f"volume list carries unknown mount_state {state!r}")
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
            driver_open=bool(raw.get("driver_open", False)),
            refnum=int(raw.get("refnum", 0)),
            window_refusals=int(raw.get("window_refusals", 0)),
            volumes=tuple(entries),
        )


def _invoke_string_reply(client: RpcClient, frame: bytes, method: int,
                         expected_request_id: int | None = None) -> str:
    """Send a pre-built frame and decode the legacy string reply.

    sse2e.rpc only knows the no-argument and single-int32 forms; these verbs take
    a string (and one takes a string plus an int32), so the frame is built here
    rather than widening that module's stated scope.
    """
    stream = client._stream          # noqa: SLF001 - same package, one wire format
    previous_timeout = stream.gettimeout()
    receive_state = "request-not-sent"
    try:
        # RpcClient.connect() uses a short timeout only for discovery. Keeping
        # that value made a healthy 15-second server bound look like a lost
        # reply after roughly two seconds. Give the server bound five seconds
        # of framing slack; this is one attempt, never an operation retry.
        stream.settimeout(20.0)
        stream.sendall(frame)
        receive_state = "waiting-reply-marker"
        rejected: list[int] = []
        while True:
            marker = client._recv_i32()  # noqa: SLF001
            if marker != RPC_MESSAGE_REPLY:
                raise RpcError(f"RPC method {method} expected REPLY, got {marker}")
            if client._recv_i32() != RPC_TYPE_STRING:      # noqa: SLF001
                raise RpcError(f"RPC method {method} did not reply with a string")
            receive_state = "waiting-length"
            length = client._recv_i32()                    # noqa: SLF001
            if length < 0 or length > 16 * 1024 * 1024:
                raise RpcError(f"RPC method {method} returned invalid length {length}")
            receive_state = f"waiting-payload:{length}"
            payload = client._recv_exact(length)           # noqa: SLF001
            receive_state = "waiting-end"
            if client._recv_i32() != RPC_MESSAGE_END:      # noqa: SLF001
                raise RpcError(f"RPC method {method} reply omitted END")
            receive_state = "waiting-ack"
            if client._recv_i32() != RPC_MESSAGE_ACK:      # noqa: SLF001
                raise RpcError(f"RPC method {method} reply omitted ACK")
            if expected_request_id is None:
                break
            try:
                decoded = json.loads(payload)
                received_id = decoded.get("request_id")
                # `bool` is an `int` subclass in Python. Exact type identity keeps
                # true, floats, and numeric strings from impersonating a request.
                if type(received_id) is not int or received_id <= 0:
                    raise ValueError("request_id is not a positive JSON integer")
            except (ValueError, AttributeError) as exc:
                raise RpcError("volume reply cannot be correlated to its request") from exc
            if received_id == expected_request_id:
                break
            # Retain the rejected identities for diagnostics, then keep reading:
            # consuming a stale frame must not consume or discard this call's valid frame.
            rejected.append(received_id)
            setattr(client, "_volume_rejected_request_ids", tuple(rejected))
            receive_state = f"rejected-request-id:{received_id}"
        receive_state = "complete"
    except (socket.timeout, OSError, RpcError) as exc:
        # A partial/late frame cannot be matched to a later request in this
        # legacy untagged stream. Close only this connection so no stale bytes
        # can be decoded as synthetic success; callers may open a fresh control
        # connection after retaining the server lifecycle log.
        stream.close()
        failure = "timed out" if isinstance(exc, socket.timeout) else "failed"
        raise RpcError(
            f"RPC method {method} {failure} after request send; "
            f"client_receive_state={receive_state}; connection closed; no retry: {exc}") from exc
    finally:
        if receive_state == "complete":
            stream.settimeout(previous_timeout)
    return payload.decode("utf-8", errors="replace")


def _string_arg(value: str) -> bytes:
    """Type tag, then the byte length WITHOUT a terminator, then the bytes.

    rpc_message_send_string() writes `strlen(str)` and the raw bytes; the peer's
    rpc_message_recv_string() allocates length+1 and terminates it itself. A
    length that counted a NUL would leave one byte of the frame unread and
    desynchronise every subsequent message on the connection.
    """
    encoded = value.encode("utf-8")
    return struct.pack("!2i", RPC_TYPE_STRING, len(encoded)) + encoded


def _call_path(client: RpcClient, method: int, path: str) -> VolumeStatus:
    request_id = next(_REQUEST_IDS)
    setattr(client, "_volume_pending_request_id", request_id)
    frame = (struct.pack("!2i", RPC_MESSAGE_START, method)
             + _string_arg(path)
             + struct.pack("!2i", RPC_TYPE_INT32, request_id)
             + struct.pack("!i", RPC_MESSAGE_END))
    status = VolumeStatus.parse(_invoke_string_reply(client, frame, method, request_id))
    setattr(client, "_volume_pending_request_id", None)
    return status


def attach(client: RpcClient, path: str, read_only: bool = False) -> VolumeStatus:
    request_id = next(_REQUEST_IDS)
    setattr(client, "_volume_pending_request_id", request_id)
    frame = (struct.pack("!2i", RPC_MESSAGE_START, METHOD_VOLUME_ATTACH)
             + _string_arg(path)
             + struct.pack("!2i", RPC_TYPE_INT32, 1 if read_only else 0)
             + struct.pack("!2i", RPC_TYPE_INT32, request_id)
             + struct.pack("!i", RPC_MESSAGE_END))
    status = VolumeStatus.parse(
        _invoke_string_reply(client, frame, METHOD_VOLUME_ATTACH, request_id))
    setattr(client, "_volume_pending_request_id", None)
    return status


def detach(client: RpcClient, path: str) -> VolumeStatus:
    return _call_path(client, METHOD_VOLUME_DETACH, path)


def window_open(client: RpcClient, path: str) -> VolumeStatus:
    """Unmount the volume and deny the guest block access to it.

    A ``refused-busy`` answer is NOT a transport or product failure: it is B1,
    and the caller must abandon the host write rather than retry into a force.
    """
    return _call_path(client, METHOD_VOLUME_WINDOW_OPEN, path)


def window_close(client: RpcClient, path: str) -> VolumeStatus:
    """Re-present, then let the RPC owner ask guest PBMountVol; never eject (B5).

    DiskRepresentDrive re-asserts dsDiskInPlace but neither posts diskEvt nor mounts.
    A standalone caller receives only that re-presentation; #332's guarded, bounded
    queue walk is the separate diskEvt fallback if no VCB appears.
    """
    return _call_path(client, METHOD_VOLUME_WINDOW_CLOSE, path)


def optical_insert(client: RpcClient, path: str) -> dict[str, Any]:
    """Insert a disc into the running guest's drive, via the shipped #513 verb.

    Its reply is NOT a VolumeStatus -- it is the optical path's own shape,
    `{"ok":true,"present":true,"generation":N}` or `{"ok":false,"error":"..."}` --
    so it is returned raw rather than forced into this module's dataclass.

    `ok:false` with an `error` mentioning ejecting first means the drive was not
    empty: the emulator requires an empty tray, so the guest must be booted
    WITHOUT an optical image for this to be usable.
    """
    frame = (struct.pack("!2i", RPC_MESSAGE_START, METHOD_OPTICAL_INSERT)
             + _string_arg(path)
             + struct.pack("!i", RPC_MESSAGE_END))
    payload = _invoke_string_reply(client, frame, METHOD_OPTICAL_INSERT)
    try:
        return json.loads(payload)
    except ValueError as exc:
        raise RpcError(f"optical insert reply is not JSON: {payload!r}") from exc


def optical_eject(client: RpcClient) -> dict[str, Any]:
    """Eject the running guest's ATAPI optical media via RPC_METHOD_OPTICAL_EJECT."""
    frame = struct.pack("!3i", RPC_MESSAGE_START, METHOD_OPTICAL_EJECT, RPC_MESSAGE_END)
    payload = _invoke_string_reply(client, frame, METHOD_OPTICAL_EJECT)
    try:
        return json.loads(payload)
    except ValueError as exc:
        raise RpcError(f"optical eject reply is not JSON: {payload!r}") from exc


def volume_list(client: RpcClient) -> VolumeList:
    frame = struct.pack("!3i", RPC_MESSAGE_START, METHOD_VOLUME_LIST, RPC_MESSAGE_END)
    return VolumeList.parse(
        _invoke_string_reply(client, frame, METHOD_VOLUME_LIST))
