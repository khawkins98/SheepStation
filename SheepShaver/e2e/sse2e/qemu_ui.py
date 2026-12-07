"""QMP channel, authoritative screendumps, and the guest-epoch state machine.

The memory-persistence campaign has to tell three things apart that look alike
from outside: a guest that restarted, a guest that shut down, and a guest the
harness killed.  Only the first two are guest agency, and only QMP reports them
-- ``RESET`` and ``SHUTDOWN`` arrive on QMP's asynchronous event stream, which
the HMP monitor (``qemu-mon.py``) does not have at all.  So epochs are counted
from events the guest actually caused, never inferred from process liveness or
from what the screen looks like.

Nothing here synthesizes UI state, events, or verdicts.  If an event did not
arrive, or arrived in a form that cannot be authenticated, the campaign says so
and the run becomes INCONCLUSIVE; a missing or unreadable observation is never
upgraded into a negative result.  QEMU is used as a behavioral oracle only.
"""
from __future__ import annotations

import json
import os
import re
import socket
from copy import deepcopy
from dataclasses import dataclass, field
from enum import IntEnum
from hashlib import sha256
from pathlib import Path
from typing import Any, Iterable


class Exit(IntEnum):
    """Campaign exit codes. Mirrors the analyzer's vocabulary deliberately."""

    PASS = 0
    FAIL = 3
    INCONCLUSIVE = 4
    REJECT = 5
    INPUT = 6


class QmpError(RuntimeError):
    """QMP transport or protocol failure.

    Never a guest verdict. The orchestrator maps this to INCONCLUSIVE: a channel
    we could not read is a gap in measurement, not evidence about the guest.
    """


#: Filenames are built from these, so they may not carry path separators or
#: anything that would let a label escape the run directory.
_SAFE_TOKEN = re.compile(r"\A[A-Za-z0-9][A-Za-z0-9._-]{0,63}\Z")


def _require_safe_token(kind: str, value: str) -> str:
    if not isinstance(value, str) or not _SAFE_TOKEN.match(value):
        raise QmpError(f"unsafe {kind} for a capture filename: {value!r}")
    return value


@dataclass(frozen=True)
class QmpEvent:
    name: str
    seconds: float
    data: dict[str, Any] = field(default_factory=dict)

    @property
    def guest_initiated(self) -> bool:
        """QEMU reports whether the guest asked, or something outside did.

        A host-issued `quit`, a SIGTERM, a SIGKILL, or a monitor-driven reset can
        also produce these events; none of them is guest agency. An absent
        ``guest`` field is treated as NOT guest-initiated, because the campaign
        may not assume agency it was not told about.
        """
        return self.data.get("guest") is True


class QmpClient:
    """Minimal QMP client: negotiate, execute, and drain events.

    Deliberately small. It exists to carry `screendump` and the event stream --
    not to become a general QEMU API. Every ambiguity fails closed.
    """

    def __init__(self, sock_path: str | Path, *, timeout: float = 30.0) -> None:
        self.sock_path = str(sock_path)
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._buffer = b""
        self._events: list[QmpEvent] = []
        self._transcript: list[dict[str, Any]] = []
        self._requests: list[dict[str, Any]] = []
        self._next_id = 0
        self.greeting: dict[str, Any] | None = None

    # -- transport ---------------------------------------------------------

    def connect(self) -> "QmpClient":
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(self.timeout)
        try:
            sock.connect(self.sock_path)
        except OSError as exc:
            sock.close()
            raise QmpError(f"cannot connect to QMP socket {self.sock_path}: {exc}") from exc
        self._sock = sock
        # Any failure from here on must not leak the socket: a half-negotiated
        # client is unusable, and a leaked fd would outlive the run.
        try:
            self.greeting = self._read_message()
            if "QMP" not in (self.greeting or {}):
                raise QmpError(f"not a QMP greeting: {self.greeting!r}")
            self._record_transcript("greeting", self.greeting)
            self.execute("qmp_capabilities")
        except BaseException:
            self.close()
            raise
        return self

    class _Quiet(Exception):
        """Internal: the drain timed out with nothing pending.

        Only :meth:`poll_events` may interpret this as "no events". Everywhere
        else a timeout is a failed observation, not silence, so it is translated
        into QmpError and the run becomes INCONCLUSIVE.
        """

    def _read_message(self, *, allow_timeout: bool = False) -> dict[str, Any]:
        """Read one JSON message.

        ``allow_timeout`` is the ONLY way to obtain the quiet sentinel, and only
        the drain path passes it. A raw ``socket.timeout`` never escapes.
        """
        if self._sock is None:
            raise QmpError("QMP client is not connected")
        while b"\n" not in self._buffer:
            try:
                chunk = self._sock.recv(65536)
            except (socket.timeout, TimeoutError, BlockingIOError) as exc:
                if allow_timeout:
                    raise self._Quiet() from exc
                raise QmpError(
                    f"timed out reading from the QMP socket after "
                    f"{self._sock.gettimeout()}s") from exc
            except OSError as exc:
                raise QmpError(f"QMP socket read failed: {exc}") from exc
            if not chunk:
                raise QmpError("QMP socket closed by peer")
            self._buffer += chunk
        line, self._buffer = self._buffer.split(b"\n", 1)
        try:
            message = json.loads(line.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise QmpError(f"malformed QMP message: {line!r}") from exc
        if not isinstance(message, dict):
            raise QmpError(f"QMP message is not an object: {message!r}")
        return message

    def execute(self, command: str, **arguments: Any) -> Any:
        """Run one command under a unique id and return only ITS reply.

        Replies are correlated by id rather than by arrival order: an unrelated
        or mis-tagged reply is a protocol violation and fails closed, because
        accepting it would attribute one command's result to another.
        """
        if self._sock is None:
            raise QmpError("QMP client is not connected")
        self._next_id += 1
        command_id = f"cmd-{self._next_id}"
        request: dict[str, Any] = {"execute": command, "id": command_id}
        if arguments:
            request["arguments"] = arguments
        wire = (json.dumps(request) + "\n").encode("utf-8")
        wire_request = json.loads(wire)
        # Outbound requests are harness facts, not QEMU messages. Keep them in
        # their own append-only ledger before send, so a failed send/reply stays
        # visible as an unmatched request instead of disappearing from evidence.
        # Record the JSON-round-tripped arguments: those are the exact types and
        # values sent on the wire (a Python tuple, for example, arrives as a list).
        self._requests.append({
            "sequence": len(self._requests),
            "id": command_id,
            "execute": command,
            "arguments": deepcopy(wire_request.get("arguments", {})),
        })
        try:
            self._sock.sendall(wire)
        except OSError as exc:
            # A broken pipe is a transport failure, not a guest result.
            raise QmpError(f"QMP send failed for {command}: {exc}") from exc
        while True:
            message = self._read_message()
            if "event" in message:
                self._record_transcript("event", message)
                self._record(message)
                continue
            if "return" not in message and "error" not in message:
                raise QmpError(f"unexpected QMP message: {message!r}")
            if message.get("id") != command_id:
                raise QmpError(
                    f"QMP reply id {message.get('id')!r} does not match "
                    f"{command_id!r} for {command}")
            self._record_transcript("reply", message)
            if "error" in message:
                raise QmpError(f"{command} failed: {message['error']}")
            return message["return"]

    def poll_events(self, *, timeout: float = 0.0) -> tuple[QmpEvent, ...]:
        """Drain pending events. ONLY a drain timeout means 'no more events'.

        Malformed JSON, EOF, a closed peer or a stray reply all raise QmpError:
        treating an unreadable channel as a quiet one would silently convert a
        broken observation into 'the guest did nothing'.
        """
        if self._sock is None:
            raise QmpError("QMP client is not connected")
        original = self._sock.gettimeout()
        self._sock.settimeout(timeout)
        try:
            while True:
                try:
                    message = self._read_message(allow_timeout=True)
                except self._Quiet:
                    break
                if "event" not in message:
                    raise QmpError(
                        f"unsolicited non-event QMP message while draining: {message!r}")
                self._record_transcript("event", message)
                self._record(message)
        finally:
            self._sock.settimeout(original)
        return tuple(self._events)

    def _record(self, message: dict[str, Any]) -> None:
        stamp = message.get("timestamp") or {}
        seconds = float(stamp.get("seconds", 0)) + float(stamp.get("microseconds", 0)) / 1e6
        self._events.append(QmpEvent(name=message["event"], seconds=seconds,
                                     data=message.get("data") or {}))

    def _record_transcript(self, kind: str, message: dict[str, Any]) -> None:
        """Keep QEMU's object intact under a separate receive-order sequence.

        QMP command ids correlate replies only. Greetings and asynchronous
        events legitimately have no id, so using ids to order the transcript
        would require the harness to forge fields QEMU never sent.
        """
        self._transcript.append({"sequence": len(self._transcript),
                                 "kind": kind,
                                 "message": deepcopy(message)})

    @property
    def events(self) -> tuple[QmpEvent, ...]:
        return tuple(self._events)

    @property
    def transcript(self) -> tuple[dict[str, Any], ...]:
        """Immutable snapshot of ordered raw greeting/reply/event records."""
        return tuple(deepcopy(self._transcript))

    @property
    def requests(self) -> tuple[dict[str, Any], ...]:
        """Immutable snapshot of outbound requests in harness-send order."""
        return tuple(deepcopy(self._requests))

    def sealed_request_record(self) -> dict[str, Any]:
        """Return the exact JSON-ready outbound ledger for immutable sealing.

        The returned object is a deep copy. Mutating it cannot rewrite client
        history, and it deliberately contains no inbound QEMU message: callers
        seal this beside, never instead of, :attr:`transcript`.
        """
        return {"schema": "qmp-request-ledger/1",
                "requests": list(deepcopy(self._requests))}

    @property
    def last_command_id(self) -> str:
        return f"cmd-{self._next_id}"

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            finally:
                self._sock = None

    def __enter__(self) -> "QmpClient":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()


_INSTALLER_BLOCK_IDS = ("installer-cd", "install-target")
_INSTALLER_BLOCK_ROLES = {
    role: {"device": f"{role}-drive", "node-name": role}
    for role in _INSTALLER_BLOCK_IDS
}
_INSTALLER_BLOCK_LABELS = frozenset(
    value for pair in _INSTALLER_BLOCK_ROLES.values() for value in pair.values())
_BLOCK_COUNTERS = ("rd_bytes", "wr_bytes", "rd_operations", "wr_operations")


def installer_blockstats_snapshot(rows: Any) -> dict[str, dict[str, int]]:
    """Bind QMP block counters to the dual-media oracle's semantic ids.

    QEMU's controller addresses are deliberately irrelevant here. Each role has
    an exact frontend/backend pair: ``device=<role>-drive`` and
    ``node-name=<role>``. A known label in any other pairing is provenance
    corruption, not a fallback identity; ``qdev`` is never used to select a
    role. The parser accepts exactly one row per role and only non-negative
    integer counters. Missing or duplicate rows are failures, never zero.
    """
    if not isinstance(rows, list):
        raise QmpError("query-blockstats did not return a list")
    found: dict[str, dict[str, int]] = {}
    for row in rows:
        if not isinstance(row, dict):
            raise QmpError("query-blockstats row is not an object")
        mentioned = _INSTALLER_BLOCK_LABELS.intersection(
            value for key in ("device", "node-name", "qdev")
            if isinstance((value := row.get(key)), str))
        if not mentioned:
            continue
        identity = next((role for role, pair in _INSTALLER_BLOCK_ROLES.items()
                         if row.get("device") == pair["device"] and
                         row.get("node-name") == pair["node-name"] and
                         row.get("qdev") not in _INSTALLER_BLOCK_LABELS), None)
        if identity is None:
            raise QmpError(
                "query-blockstats installer role has a foreign, missing, "
                f"swapped, or collided device/node-name pair: {row!r}")
        if identity in found:
            raise QmpError(f"duplicate query-blockstats row for {identity}")
        stats = row.get("stats")
        if not isinstance(stats, dict):
            raise QmpError(f"query-blockstats row for {identity} has no stats")
        counters: dict[str, int] = {}
        for name in _BLOCK_COUNTERS:
            value = stats.get(name)
            if not isinstance(value, int) or isinstance(value, bool) or value < 0:
                raise QmpError(
                    f"query-blockstats {identity}.{name} is not a non-negative integer")
            counters[name] = value
        found[identity] = counters
    missing = [identity for identity in _INSTALLER_BLOCK_IDS if identity not in found]
    if missing:
        raise QmpError(f"query-blockstats omitted installer media: {missing}")
    if found["installer-cd"]["wr_bytes"] or found["installer-cd"]["wr_operations"]:
        raise QmpError("read-only installer CD reports writes")
    return found


def installer_blockstats_delta(before: dict[str, dict[str, int]],
                               after: dict[str, dict[str, int]]) \
        -> dict[str, dict[str, int]]:
    """Return a same-run monotonic delta; refuse resets and fixed baselines."""
    delta: dict[str, dict[str, int]] = {}
    for identity in _INSTALLER_BLOCK_IDS:
        if set(before.get(identity, {})) != set(_BLOCK_COUNTERS) or \
                set(after.get(identity, {})) != set(_BLOCK_COUNTERS):
            raise QmpError(f"blockstats snapshots lack exact {identity} counters")
        delta[identity] = {}
        for name in _BLOCK_COUNTERS:
            start, end = before[identity][name], after[identity][name]
            if (not isinstance(start, int) or isinstance(start, bool) or start < 0 or
                    not isinstance(end, int) or isinstance(end, bool) or end < start):
                raise QmpError(f"blockstats counter regressed: {identity}.{name}")
            delta[identity][name] = end - start
    if delta["installer-cd"]["wr_bytes"] or delta["installer-cd"]["wr_operations"]:
        raise QmpError("read-only installer CD write delta is nonzero")
    return delta


def installer_block_backings(rows: Any, *, installer_cd: str,
                             install_target: str) -> dict[str, dict[str, Any]]:
    """Authenticate semantic QMP nodes against their live backing files.

    ``query-blockstats`` establishes counter ownership, not which host file a
    node currently opens. This separately consumes ``query-named-block-nodes``
    (and tolerates QEMU versions that wrap the same fields in ``inserted``),
    requiring exact canonical paths and the intended read-only polarity.
    """
    if not isinstance(rows, list):
        raise QmpError("query-named-block-nodes did not return a list")
    expected = {
        "installer-cd": (os.path.realpath(installer_cd), True),
        "install-target": (os.path.realpath(install_target), False),
    }
    found: dict[str, dict[str, Any]] = {}
    for row in rows:
        if not isinstance(row, dict):
            raise QmpError("query-named-block-nodes row is not an object")
        body = row.get("inserted") if isinstance(row.get("inserted"), dict) else row
        identity = body.get("node-name") or row.get("node-name")
        if identity not in expected:
            continue
        if identity in found:
            raise QmpError(f"duplicate live block node for {identity}")
        path = body.get("file")
        read_only = body.get("ro")
        if not isinstance(path, str) or not path:
            raise QmpError(f"live block node {identity} has no backing file")
        if not isinstance(read_only, bool):
            raise QmpError(f"live block node {identity} has no read-only state")
        wanted_path, wanted_read_only = expected[identity]
        actual_path = os.path.realpath(path)
        if actual_path != wanted_path or read_only is not wanted_read_only:
            raise QmpError(
                f"live block node {identity} backing differs: "
                f"path={actual_path!r} ro={read_only!r}")
        found[identity] = {"node-name": identity, "file": actual_path,
                           "readOnly": read_only}
    missing = [identity for identity in expected if identity not in found]
    if missing:
        raise QmpError(f"live block graph omitted installer media: {missing}")
    return found


def verify_qmp_request_reply_frames(request_record: dict[str, Any], transcript,
                                    frames) -> dict[str, Any]:
    """Join every outbound request to one authentic reply and every frame.

    Replies prove only that QEMU answered an id. This verifier supplies the
    missing command meaning from the separately sealed outbound ledger, then
    binds each ``screendump`` request's exact filename to exactly one typed frame
    receipt. Missing, duplicate, extra, or cross-command evidence fails closed.
    """
    if not isinstance(request_record, dict) or set(request_record) != {
            "schema", "requests"}:
        raise QmpError("QMP request record has an invalid shape")
    if request_record.get("schema") != "qmp-request-ledger/1":
        raise QmpError("QMP request record has an unsupported schema")
    requests = request_record.get("requests")
    if not isinstance(requests, list) or not requests:
        raise QmpError("QMP request record carries no requests")

    by_id: dict[str, dict[str, Any]] = {}
    for sequence, request in enumerate(requests):
        if not isinstance(request, dict) or set(request) != {
                "sequence", "id", "execute", "arguments"}:
            raise QmpError(f"QMP request {sequence} has an invalid shape")
        if request["sequence"] != sequence:
            raise QmpError(f"QMP request {sequence} has a non-contiguous sequence")
        command_id = request["id"]
        if not isinstance(command_id, str) or not command_id:
            raise QmpError(f"QMP request {sequence} has no command id")
        if command_id in by_id:
            raise QmpError(f"duplicate QMP request id {command_id!r}")
        if not isinstance(request["execute"], str) or not request["execute"]:
            raise QmpError(f"QMP request {sequence} has no execute name")
        if not isinstance(request["arguments"], dict):
            raise QmpError(f"QMP request {sequence} arguments are not an object")
        by_id[command_id] = request

    replies: dict[str, dict[str, Any]] = {}
    for receive_sequence, record in enumerate(transcript):
        if not isinstance(record, dict) or set(record) != {
                "sequence", "kind", "message"}:
            raise QmpError(f"QMP transcript record {receive_sequence} has an invalid shape")
        if record["sequence"] != receive_sequence:
            raise QmpError(
                f"QMP transcript record {receive_sequence} has a non-contiguous sequence")
        kind = record["kind"]
        if kind not in ("greeting", "event", "reply"):
            raise QmpError(
                f"QMP transcript record {receive_sequence} has unknown kind {kind!r}")
        if kind != "reply":
            continue
        message = record["message"]
        if not isinstance(message, dict) or \
                (("return" in message) == ("error" in message)):
            raise QmpError(f"QMP reply {receive_sequence} has an invalid shape")
        command_id = message.get("id")
        if command_id in replies:
            raise QmpError(f"duplicate QMP reply id {command_id!r}")
        if command_id not in by_id:
            raise QmpError(f"unmatched QMP reply id {command_id!r}")
        if "error" in message:
            raise QmpError(f"QMP request {command_id!r} returned an error")
        replies[command_id] = {"sequence": receive_sequence,
                               "message": deepcopy(message)}
    missing_replies = [command_id for command_id in by_id if command_id not in replies]
    if missing_replies:
        raise QmpError(f"QMP requests have no replies: {missing_replies!r}")

    frame_by_id: dict[str, Any] = {}
    for index, frame in enumerate(frames):
        if not isinstance(frame, Screendump):
            raise QmpError(f"frame {index} is not a typed Screendump receipt")
        command_id = getattr(frame, "qmp_command_id", None)
        if not isinstance(command_id, str) or not command_id:
            raise QmpError(f"frame {index} has no QMP command id")
        if command_id in frame_by_id:
            raise QmpError(f"duplicate frame receipt for QMP id {command_id!r}")
        request = by_id.get(command_id)
        if request is None:
            raise QmpError(f"frame {index} references unmatched QMP id {command_id!r}")
        if request["execute"] != "screendump":
            raise QmpError(
                f"frame {index} references non-screendump request {command_id!r}")
        arguments = request["arguments"]
        if set(arguments) != {"filename"} or not isinstance(arguments["filename"], str):
            raise QmpError(f"screendump request {command_id!r} has invalid arguments")
        if str(getattr(frame, "path", "")) != arguments["filename"]:
            raise QmpError(
                f"frame {index} path does not match request {command_id!r}")
        frame_by_id[command_id] = frame

    screendumps = [request for request in requests
                   if request["execute"] == "screendump"]
    missing_frames = [request["id"] for request in screendumps
                      if request["id"] not in frame_by_id]
    if missing_frames:
        raise QmpError(f"screendump requests have no frame receipts: {missing_frames!r}")
    if len(frame_by_id) != len(screendumps):
        raise QmpError("frame receipts do not join one-to-one to screendump requests")

    return {
        "schema": "qmp-request-reply-frame-joins/1",
        "requests": len(requests),
        "replies": len(replies),
        "frames": len(frame_by_id),
        "screendumps": [
            {"request_sequence": request["sequence"],
             "reply_sequence": replies[request["id"]]["sequence"],
             "command_id": request["id"],
             "filename": request["arguments"]["filename"],
             "frame_nonce": frame_by_id[request["id"]].nonce,
             "frame_sequence": frame_by_id[request["id"]].seq}
            for request in screendumps
        ],
    }


# -- authoritative screendumps ---------------------------------------------

@dataclass(frozen=True)
class Screendump:
    """A QMP-captured frame. VNC frames guide input; these are the evidence."""

    path: Path
    nonce: str
    seq: int
    raw_sha256: str
    normalized_sha256: str
    pid: int
    start_token: str
    epoch: int
    step: str
    qmp_command_id: str

    def as_record(self) -> dict[str, str | int]:
        return {"path": self.path.name, "nonce": self.nonce, "seq": self.seq,
                "raw_sha256": self.raw_sha256,
                "normalized_sha256": self.normalized_sha256,
                "pid": self.pid, "start_token": self.start_token,
                "epoch": self.epoch, "step": self.step,
                "qmp_command_id": self.qmp_command_id}


def read_frame_blob(path: str | Path) -> bytes:
    """Read a frame ONCE into an immutable buffer, proving it did not move.

    Everything downstream -- the raw hash, the decode, the normalized hash and
    the pixel classification -- must derive from this single buffer. Reading the
    path more than once is a time-of-check/time-of-use hole: the bytes that were
    hashed could differ from the bytes that were classified, and an acceptance
    claim would then describe a frame nobody verified.

    The descriptor is stat'd before and after the read, so a file swapped
    underneath us is refused rather than silently half-read.
    """
    fd = os.open(path, os.O_RDONLY)
    try:
        before = os.fstat(fd)
        chunks: list[bytes] = []
        while True:
            chunk = os.read(fd, 1 << 20)
            if not chunk:
                break
            chunks.append(chunk)
        after = os.fstat(fd)
    finally:
        os.close(fd)
    blob = b"".join(chunks)
    if (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns) != \
       (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns):
        raise QmpError(f"frame changed while it was being read: {path}")
    if len(blob) != after.st_size:
        raise QmpError(f"short read of frame {path}: {len(blob)} of {after.st_size} bytes")
    return blob


def decode_frame(blob: bytes):
    """Decode an in-memory frame. Never touches the filesystem."""
    from io import BytesIO

    from PIL import Image  # imported lazily: hashing must not require a display

    with Image.open(BytesIO(blob)) as image:
        return image.convert("RGB")


def normalized_sha256_from_bytes(blob: bytes) -> str:
    """Hash the decoded pixels of an in-memory frame, not the container.

    A PPM carries a header whose whitespace and comments QEMU may vary between
    builds; two byte-different files can be the same picture. The raw hash pins
    the artifact, this one pins what was actually displayed.
    """
    return sha256(decode_frame(blob).tobytes()).hexdigest()


def normalized_frame_sha256(path: str | Path) -> str:
    """Convenience wrapper for callers holding only a path.

    Still single-read: it reads one blob and derives the hash from it. Code that
    also classifies the frame must use :func:`read_frame_blob` directly so the
    hash and the classification share one buffer.
    """
    return normalized_sha256_from_bytes(read_frame_blob(path))


class ScreendumpRecorder:
    """Issues QMP screendumps with a monotonic seq under one campaign nonce.

    Each capture is bound to the process (pid, start token) and to the campaign
    position (epoch, step) that requested it, so a frame can never be re-read
    later as evidence for a different moment.
    """

    def __init__(self, client: QmpClient, out_dir: str | Path, nonce: str, *,
                 pid: int, start_token: str) -> None:
        self.client = client
        self.out_dir = Path(out_dir)
        self.nonce = _require_safe_token("nonce", nonce)
        self.pid = pid
        self.start_token = _require_safe_token("start token", start_token)
        self._seq = 0

    def capture(self, label: str, *, epoch: int, step: str) -> Screendump:
        label = _require_safe_token("label", label)
        self._seq += 1
        path = self.out_dir / f"{self.nonce}-{self._seq:03d}-{label}.ppm"
        # Claim the name exclusively. An existing file here is a stale artifact
        # or a seq collision; either way this capture would be indistinguishable
        # from someone else's, so refuse rather than overwrite.
        try:
            fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644)
        except FileExistsError as exc:
            raise QmpError(f"refusing to overwrite an existing capture: {path}") from exc
        os.close(fd)
        # Capture, validation, decode and hashing all share one cleanup path: a
        # nonempty but undecodable file is just as useless as an empty one, and
        # leaving either behind would let a later reader mistake it for a frame.
        try:
            self.client.execute("screendump", filename=str(path))
            if not path.is_file():
                raise QmpError(f"screendump produced no frame: {path}")
            # ONE read. Both receipt hashes and the validity check derive from
            # this single buffer, so the receipt cannot describe bytes other
            # than the ones that were actually validated.
            blob = read_frame_blob(path)
            if not blob:
                raise QmpError(f"screendump produced no frame: {path}")
            raw_sha256 = sha256(blob).hexdigest()
            try:
                normalized = normalized_sha256_from_bytes(blob)
            except QmpError:
                raise
            except Exception as exc:      # PIL/decoder failure on a bad frame
                raise QmpError(
                    f"screendump produced an undecodable frame: {path} ({exc})") from exc
        except BaseException:
            path.unlink(missing_ok=True)
            raise
        return Screendump(
            path=path, nonce=self.nonce, seq=self._seq,
            raw_sha256=raw_sha256, normalized_sha256=normalized,
            pid=self.pid, start_token=self.start_token, epoch=epoch, step=step,
            qmp_command_id=self.client.last_command_id,
        )


# -- guest epoch state machine ---------------------------------------------

@dataclass(frozen=True)
class EpochVerdict:
    admissible: bool
    reason: str
    epochs: int
    clean_guest_shutdown: bool


class EpochTracker:
    """Counts guest boot epochs from QMP events for ONE QEMU process.

    Epoch 0 begins at launch. A **guest-initiated** ``RESET`` opens the next
    epoch while the process, its PID and its start token stay the same -- that is
    what distinguishes an authentic ``Special > Restart`` from a relaunch. A
    guest-initiated ``SHUTDOWN`` ends the process and opens no epoch.

    Anything else that ends or restarts the run -- a host ``quit``, a monitor
    reset, SIGTERM, SIGKILL, or an event QEMU did not attribute to the guest --
    makes the run INADMISSIBLE. The disk is then not evidence, because the
    campaign cannot say the guest reached that state on its own.

    The pid and start token here are labels for the record. Orchestration must
    verify independently that the process is the same one; a tracker cannot.
    """

    def __init__(self, pid: int, start_token: str) -> None:
        self.pid = pid
        self.start_token = start_token
        self.epochs = 1
        self.shutdown_seen = False
        self._inadmissible: str | None = None
        self._observed: list[QmpEvent] = []
        self._ingested = 0

    def note_forced_cleanup(self, how: str) -> None:
        """Record that the harness, not the guest, ended the run."""
        self._mark(f"run ended by harness ({how}), not by the guest")

    def consume(self, events: Iterable[QmpEvent]) -> None:
        """Ingest the CUMULATIVE event sequence, processing only what is new.

        Contract: callers pass the whole stream so far (``QmpClient.events``),
        never an incremental slice. De-duplication is by ingestion POSITION, not
        by value, because two genuinely distinct RESETs can carry identical
        fields and collapsing them by equality would lose an epoch.

        A sequence that shrinks, or whose prefix disagrees with what was already
        ingested, is rejected as not append-only. That check does NOT make every
        incremental caller loud: consecutive value-identical slices can match the
        stored prefix and be dropped silently, surfacing only later as an epoch
        mismatch. It narrows the failure, it does not eliminate it.
        """
        sequence = list(events)
        if len(sequence) < self._ingested:
            self._mark("event sequence shrank; the stream is not append-only")
            return
        # The caller must hand back the CUMULATIVE stream (QmpClient.events), not
        # an incremental slice. Verifying the prefix makes that contract loud: an
        # incremental caller would otherwise silently drop every event it passed,
        # which reads downstream as "the guest did nothing".
        if sequence[:self._ingested] != self._observed:
            self._mark("event stream is not a consistent append-only sequence")
            return
        fresh = sequence[self._ingested:]
        self._ingested = len(sequence)
        for event in fresh:
            self._observed.append(event)
            if event.name == "RESET":
                if not event.guest_initiated:
                    self._mark("RESET was not guest-initiated")
                    continue
                if self.shutdown_seen:
                    self._mark("RESET arrived after SHUTDOWN")
                    continue
                self.epochs += 1
            elif event.name == "SHUTDOWN":
                if not event.guest_initiated:
                    self._mark("SHUTDOWN was not guest-initiated")
                self.shutdown_seen = True

    def _mark(self, reason: str) -> None:
        if self._inadmissible is None:
            self._inadmissible = reason

    def verdict(self, *, expected_epochs: int,
                require_shutdown: bool = True) -> EpochVerdict:
        if self._inadmissible is not None:
            return EpochVerdict(False, self._inadmissible, self.epochs,
                                self.shutdown_seen)
        if self.epochs != expected_epochs:
            return EpochVerdict(
                False, f"expected {expected_epochs} guest epoch(s), observed {self.epochs}",
                self.epochs, self.shutdown_seen)
        if require_shutdown and not self.shutdown_seen:
            return EpochVerdict(False, "no guest-initiated SHUTDOWN was observed",
                                self.epochs, self.shutdown_seen)
        return EpochVerdict(True, "guest-initiated epochs and shutdown observed",
                            self.epochs, self.shutdown_seen)

    def as_record(self) -> dict[str, Any]:
        return {
            "pid": self.pid,
            "start_token": self.start_token,
            "epochs": self.epochs,
            "shutdown_seen": self.shutdown_seen,
            "inadmissible_reason": self._inadmissible,
            "events": [{"event": e.name, "seconds": e.seconds,
                        "guest": e.guest_initiated} for e in self._observed],
        }
