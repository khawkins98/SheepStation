"""Fail-closed QEMU simpletrace evidence for the Q1a input feasibility arm.

The binary trace is authoritative only for record order within one QEMU
process.  Stock QEMU's CUDA/ADB events omit fields needed to prove delivery,
so this module reports that boundary as INCONCLUSIVE instead of reconstructing
``olen``, packet generations, or TIP/TACK state from adjacency.
"""
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import struct


HEADER_EVENT_ID = 0xffffffffffffffff
HEADER_MAGIC = 0xf2b177cb0aa429b4
DROPPED_EVENT_ID = 0xfffffffffffffffe
# Tier-2 format reference: QEMU v11.0.2 scripts/simpletrace.py.  Keeping this
# bounded decoder local avoids importing QEMU tooling while preserving its
# record order and, critically, its explicit dropped-event signal.
# https://gitlab.com/qemu-project/qemu/-/blob/v11.0.2/scripts/simpletrace.py
RECORD_MAPPING = 0
RECORD_EVENT = 1
HEADER = struct.Struct("=QQQ")
RECORD_HEADER = struct.Struct("=QQII")
U32 = struct.Struct("=L")
U64 = struct.Struct("=Q")

CORE_INTERESTING = {
    "input_event_btn", "input_event_sync", "adb_device_mouse_readreg",
    "cuda_packet_send", "cuda_packet_send_data", "cuda_data_recv",
}
QMP_INTERESTING = {
    "qmp_enter_input_send_event", "qmp_exit_input_send_event",
    "qmp_enter_screendump", "qmp_exit_screendump",
}
INTERESTING = CORE_INTERESTING | QMP_INTERESTING
REQUIRED_AUTHORITY = {
    "adb_device_mouse_readreg": {"olen"},
    "cuda_packet_send": {"generation"},
    "cuda_packet_send_data": {"generation", "i"},
    "cuda_data_recv": {"generation", "i", "tip", "tack"},
}


class SimpletraceEvidenceError(ValueError):
    pass


@dataclass(frozen=True)
class TraceEventSchema:
    name: str
    arguments: tuple[tuple[str, str], ...]


@dataclass(frozen=True)
class NativeTraceEvent:
    ordinal: int
    name: str
    timestamp_ns: int
    pid: int
    arguments: tuple[tuple[str, object], ...]

    def argument(self, name):
        return dict(self.arguments).get(name)


@dataclass(frozen=True)
class SimpletraceInputReceipt:
    verdict: str
    reason: str
    trace_sha256: str
    schema_sha256: str
    pid: int
    native_event_count: int
    report_count: int
    missing_authority: tuple[str, ...]


@dataclass(frozen=True)
class ExtendedSimpletraceInputReceipt:
    verdict: str
    trace_sha256: str
    schema_sha256: str
    pid: int
    native_event_count: int
    generations: tuple[int, int]


@dataclass(frozen=True)
class QmpBoundInputFrameReceipt:
    verdict: str
    trace_sha256: str
    schema_sha256: str
    pid: int
    input_command_id: str
    frame_command_id: str
    frame_step: str
    generation: int


_EVENT = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\((.*)\)\s+")
_ARG = re.compile(r"^(.*?[\s*])([A-Za-z_][A-Za-z0-9_]*)$")


def _sha256(data):
    return hashlib.sha256(data).hexdigest()


def parse_trace_schema(data):
    """Parse the small trace-events subset needed to decode Q1a records."""
    result = {}
    for raw in data.decode("utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        match = _EVENT.match(line)
        if not match or match.group(1) not in INTERESTING:
            continue
        arguments = []
        body = match.group(2).strip()
        if body and body != "void":
            for item in body.split(","):
                arg = _ARG.match(item.strip())
                if not arg:
                    raise SimpletraceEvidenceError(
                        f"unsupported trace schema argument: {item.strip()!r}")
                arguments.append((arg.group(1).strip(), arg.group(2)))
        schema = TraceEventSchema(match.group(1), tuple(arguments))
        if schema.name in result:
            raise SimpletraceEvidenceError(f"duplicate trace schema event: {schema.name}")
        result[schema.name] = schema
    missing = CORE_INTERESTING - result.keys()
    if missing:
        raise SimpletraceEvidenceError(f"trace schema lacks events: {sorted(missing)}")
    return result


def _read_exact(blob, offset, length, what):
    end = offset + length
    if end > len(blob):
        raise SimpletraceEvidenceError(f"truncated simpletrace {what}")
    return blob[offset:end], end


def _decode_payload(payload, schema):
    values, offset = [], 0
    for kind, name in schema.arguments:
        if "char *" in kind or "char*" in kind:
            raw, offset = _read_exact(payload, offset, U32.size, f"{schema.name} string length")
            length = U32.unpack(raw)[0]
            raw, offset = _read_exact(payload, offset, length, f"{schema.name} string")
            try:
                value = raw.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise SimpletraceEvidenceError(f"invalid {schema.name} string") from exc
        else:
            raw, offset = _read_exact(payload, offset, U64.size, f"{schema.name} argument")
            value = U64.unpack(raw)[0]
        values.append((name, value))
    if offset != len(payload):
        raise SimpletraceEvidenceError(f"{schema.name} payload has extra bytes")
    return tuple(values)


def parse_simpletrace(trace_data, schemas):
    """Return interesting events in their native binary record order."""
    header, offset = _read_exact(trace_data, 0, HEADER.size, "header")
    event_id, magic, version = HEADER.unpack(header)
    if (event_id, magic, version) != (HEADER_EVENT_ID, HEADER_MAGIC, 4):
        raise SimpletraceEvidenceError("unsupported simpletrace header")
    mappings, names, result, ordinal = {}, {}, [], 0
    while offset < len(trace_data):
        raw, offset = _read_exact(trace_data, offset, U64.size, "record type")
        record_type = U64.unpack(raw)[0]
        if record_type == RECORD_MAPPING:
            raw, offset = _read_exact(trace_data, offset, 12, "mapping header")
            mapped_id = U64.unpack(raw[:8])[0]
            length = U32.unpack(raw[8:])[0]
            raw_name, offset = _read_exact(trace_data, offset, length, "mapping name")
            try:
                name = raw_name.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise SimpletraceEvidenceError("invalid mapping name") from exc
            if mapped_id in mappings or name in names:
                raise SimpletraceEvidenceError("duplicate or ambiguous simpletrace mapping")
            mappings[mapped_id], names[name] = name, mapped_id
            continue
        if record_type != RECORD_EVENT:
            raise SimpletraceEvidenceError(f"unknown simpletrace record type {record_type}")
        raw, offset = _read_exact(trace_data, offset, RECORD_HEADER.size, "event header")
        mapped_id, timestamp, length, pid = RECORD_HEADER.unpack(raw)
        if length < RECORD_HEADER.size:
            raise SimpletraceEvidenceError("invalid simpletrace event length")
        payload, offset = _read_exact(trace_data, offset, length - RECORD_HEADER.size,
                                      "event payload")
        ordinal += 1
        if mapped_id == DROPPED_EVENT_ID:
            raise SimpletraceEvidenceError("Dropped_Event makes native ordering incomplete")
        if mapped_id not in mappings:
            raise SimpletraceEvidenceError("event precedes or lacks its mapping")
        name = mappings[mapped_id]
        if name in INTERESTING:
            result.append(NativeTraceEvent(
                ordinal, name, timestamp, pid, _decode_payload(payload, schemas[name])))
    return tuple(result)


def _require_report(rows, pos, down):
    expected = ("input_event_btn", "input_event_sync",
                "adb_device_mouse_readreg", "cuda_packet_send")
    if tuple(row.name for row in rows[pos:pos + 4]) != expected:
        raise SimpletraceEvidenceError("ambiguous or intervening input packet join")
    button, _sync, read, send = rows[pos:pos + 4]
    if bool(button.argument("down")) != down or read.argument("reg") != 0:
        raise SimpletraceEvidenceError("input report polarity or ADB register is wrong")
    length = send.argument("len")
    if not isinstance(length, int) or not 2 <= length <= 16:
        raise SimpletraceEvidenceError("CUDA packet length is not bounded")
    pos += 4
    send_rows = rows[pos:pos + length]
    if (len(send_rows) != length or
            any(row.name != "cuda_packet_send_data" for row in send_rows) or
            [row.argument("i") for row in send_rows] != list(range(length))):
        raise SimpletraceEvidenceError("ambiguous, extra, or incomplete CUDA send join")
    pos += length
    recv_rows = rows[pos:pos + length]
    if len(recv_rows) != length or any(row.name != "cuda_data_recv" for row in recv_rows):
        raise SimpletraceEvidenceError("ambiguous, intervening, or incomplete CUDA receive join")
    if [row.argument("data") for row in send_rows] != [
            row.argument("data") for row in recv_rows]:
        raise SimpletraceEvidenceError("CUDA send and receive payloads differ")
    if [row.argument("data") for row in send_rows[-2:]] != [
            read.argument("val0"), read.argument("val1")]:
        raise SimpletraceEvidenceError("CUDA payload does not match the ADB report")
    return pos + length


def collect_input_receipt(trace_path, schema_path, *, expected_pid):
    """Validate one down/up sequence and state stock QEMU's authority limit."""
    trace_data = Path(trace_path).read_bytes()
    schema_data = Path(schema_path).read_bytes()
    schemas = parse_trace_schema(schema_data)
    rows = parse_simpletrace(trace_data, schemas)
    if not rows:
        raise SimpletraceEvidenceError("simpletrace has no Q1a input events")
    pids = {row.pid for row in rows}
    if pids != {expected_pid}:
        raise SimpletraceEvidenceError("simpletrace mixes or mismatches process authority")
    pos = _require_report(rows, 0, True)
    pos = _require_report(rows, pos, False)
    if pos != len(rows):
        raise SimpletraceEvidenceError("extra Q1a events make the packet join ambiguous")
    missing = tuple(sorted(
        f"{event}.{field}"
        for event, fields in REQUIRED_AUTHORITY.items()
        for field in fields
        if field not in {name for _kind, name in schemas[event].arguments}))
    if not missing:
        # This decoder deliberately knows only the stock schema.  Merely adding
        # field names cannot confer their state-machine semantics; an extended
        # producer needs its own reviewed verifier before it can say AUTHENTIC.
        raise SimpletraceEvidenceError(
            "extended trace authority requires a schema-specific verifier")
    return SimpletraceInputReceipt(
        "INCONCLUSIVE",
        "native order and byte flow are authentic, but the trace schema omits delivery authority",
        _sha256(trace_data), _sha256(schema_data), expected_pid, len(rows), 2, missing)


def _require_extended_report(rows, pos, down, previous_generation,
                             expected_adb_addr, expected_adb_handler):
    expected = ("input_event_btn", "input_event_sync",
                "adb_device_mouse_readreg", "cuda_packet_send")
    if tuple(row.name for row in rows[pos:pos + 4]) != expected:
        raise SimpletraceEvidenceError("ambiguous or intervening extended input join")
    button, _sync, read, send = rows[pos:pos + 4]
    if button.argument("btn") != "left" or bool(button.argument("down")) != down:
        raise SimpletraceEvidenceError("extended button identity or polarity is wrong")
    if (read.argument("addr") != expected_adb_addr or
            read.argument("handler") != expected_adb_handler or
            read.argument("reg") != 0 or read.argument("olen") != 2):
        raise SimpletraceEvidenceError("ADB read lacks exact nonempty mouse authority")
    if (((read.argument("val0") & 0x80) == 0) != down):
        raise SimpletraceEvidenceError("ADB report polarity is wrong")
    generation, length = send.argument("generation"), send.argument("len")
    if not isinstance(generation, int) or generation <= 0 or generation >= (1 << 64) - 1:
        raise SimpletraceEvidenceError("CUDA generation wrapped or reset")
    if previous_generation is not None and generation != previous_generation + 1:
        raise SimpletraceEvidenceError("CUDA generation is not consecutive")
    if not isinstance(length, int) or not 2 <= length <= 16:
        raise SimpletraceEvidenceError("CUDA packet length is not bounded")
    pos += 4
    sent = rows[pos:pos + length]
    if len(sent) != length or any(r.name != "cuda_packet_send_data" for r in sent):
        raise SimpletraceEvidenceError("CUDA packet was overwritten, dropped, or incomplete")
    if any((r.argument("generation"), r.argument("i"), r.argument("len")) !=
           (generation, i, length) for i, r in enumerate(sent)):
        raise SimpletraceEvidenceError("CUDA send identity/index/length differs")
    pos += length
    received = rows[pos:pos + length]
    if len(received) != length or any(r.name != "cuda_data_recv" for r in received):
        raise SimpletraceEvidenceError("CUDA receive was overwritten, dropped, or incomplete")
    if any((r.argument("generation"), r.argument("i"), r.argument("len")) !=
           (generation, i, length) for i, r in enumerate(received)):
        raise SimpletraceEvidenceError("CUDA receive identity/index/length differs")
    if [r.argument("data") for r in sent] != [r.argument("data") for r in received]:
        raise SimpletraceEvidenceError("CUDA send and receive payloads differ")
    if [r.argument("data") for r in sent[-2:]] != [read.argument("val0"), read.argument("val1")]:
        raise SimpletraceEvidenceError("CUDA payload does not match the ADB report")
    if any(r.argument("tip") != 1 for r in received):
        raise SimpletraceEvidenceError("TIP was not asserted during guest receive")
    if [r.argument("treq") for r in received] != [1] * (length - 1) + [0]:
        raise SimpletraceEvidenceError("TREQ completion state is not exact")
    tack = [r.argument("tack") for r in received]
    if any(v not in (0, 1) for v in tack) or any(a == b for a, b in zip(tack, tack[1:])):
        raise SimpletraceEvidenceError("TACK did not alternate for every guest receive")
    return pos + length, generation


def collect_extended_input_receipt(trace_path, schema_path, *, expected_pid,
                                   expected_schema_sha256, expected_adb_addr,
                                   expected_adb_handler):
    """Authenticate one exact down/up receipt from the patched QEMU schema."""
    trace_data, schema_data = Path(trace_path).read_bytes(), Path(schema_path).read_bytes()
    if _sha256(schema_data) != expected_schema_sha256:
        raise SimpletraceEvidenceError("extended trace schema differs from preregistration")
    schemas = parse_trace_schema(schema_data)
    exact = {
        "adb_device_mouse_readreg": ("addr", "handler", "reg", "olen", "val0", "val1"),
        "cuda_packet_send": ("generation", "len"),
        "cuda_packet_send_data": ("generation", "i", "len", "data"),
        "cuda_data_recv": ("generation", "i", "len", "data", "tip", "tack", "treq"),
    }
    for name, arguments in exact.items():
        if tuple(arg for _kind, arg in schemas[name].arguments) != arguments:
            raise SimpletraceEvidenceError(f"extended trace schema mismatch: {name}")
    rows = parse_simpletrace(trace_data, schemas)
    if not rows or {r.pid for r in rows} != {expected_pid}:
        raise SimpletraceEvidenceError("extended trace mixes or mismatches process authority")
    if not 0 <= expected_adb_addr <= 15 or expected_adb_handler not in (1, 2):
        raise SimpletraceEvidenceError("ADB topology was not preregistered exactly")
    pos, first = _require_extended_report(
        rows, 0, True, None, expected_adb_addr, expected_adb_handler)
    pos, second = _require_extended_report(
        rows, pos, False, first, expected_adb_addr, expected_adb_handler)
    if pos != len(rows):
        raise SimpletraceEvidenceError("extra extended events make the receipt ambiguous")
    return ExtendedSimpletraceInputReceipt("AUTHENTIC", _sha256(trace_data),
                                           _sha256(schema_data), expected_pid,
                                           len(rows), (first, second))


def collect_qmp_bound_input_receipt(trace_path, schema_path, *, expected_pid,
                                    expected_schema_sha256, expected_adb_addr,
                                    expected_adb_handler, request_record, frames,
                                    frame_step="apple-menu-held"):
    """Authenticate the held-menu down report inside an eight-frame workflow.

    This proves only the unique button-down command, its CUDA delivery and the
    completed held frame. Other calibration frames remain visual evidence; a
    release/restoration receipt is deliberately not inferred from them.
    """
    trace_data, schema_data = Path(trace_path).read_bytes(), Path(schema_path).read_bytes()
    if _sha256(schema_data) != expected_schema_sha256:
        raise SimpletraceEvidenceError("QMP-bound schema differs from preregistration")
    schemas = parse_trace_schema(schema_data)
    for name in QMP_INTERESTING:
        if name not in schemas:
            raise SimpletraceEvidenceError(f"QMP-bound schema lacks {name}")
    if not isinstance(request_record, dict) or request_record.get("schema") != "qmp-request-ledger/1":
        raise SimpletraceEvidenceError("outbound QMP request ledger is invalid")
    requests = request_record.get("requests")
    if not isinstance(requests, list):
        raise SimpletraceEvidenceError("outbound QMP requests are missing")
    by_id = {r.get("id"): r for r in requests if isinstance(r, dict)}
    held = [f for f in frames if getattr(f, "step", None) == frame_step]
    if len(held) != 1:
        raise SimpletraceEvidenceError("eight-frame ledger lacks one unique held-menu frame")
    frame_id = getattr(held[0], "qmp_command_id", None)
    frame_request = by_id.get(frame_id)
    if not isinstance(frame_request, dict) or frame_request.get("execute") != "screendump":
        raise SimpletraceEvidenceError("held frame does not bind a screendump request id")
    frame_index = requests.index(frame_request)
    candidates = []
    for request in requests[:frame_index]:
        if request.get("execute") == "screendump":
            candidates.clear()
        elif request.get("execute") == "input-send-event":
            args = request.get("arguments")
            events = args.get("events") if isinstance(args, dict) else None
            if events == [{"type": "btn", "data": {"down": True, "button": "left"}}]:
                candidates.append(request)
    if len(candidates) != 1:
        raise SimpletraceEvidenceError("held frame has no unique preceding left-button-down id")
    input_request = candidates[0]
    rows = parse_simpletrace(trace_data, schemas)
    if not rows or {r.pid for r in rows} != {expected_pid}:
        raise SimpletraceEvidenceError("QMP-bound trace mixes process authority")
    matches = []
    for pos, row in enumerate(rows):
        if row.name != "qmp_enter_input_send_event" or \
                _json_object(row.argument("json")) != input_request["arguments"]:
            continue
        start = pos
        enter, pos = _take_native(rows, pos, "qmp_enter_input_send_event")
        button, pos = _take_native(rows, pos, "input_event_btn")
        sync, pos = _take_native(rows, pos, "input_event_sync")
        exit_row, pos = _take_native(rows, pos, "qmp_exit_input_send_event")
        if exit_row.argument("succeeded") != 1 or exit_row.argument("result") != "{}":
            raise SimpletraceEvidenceError("input-send-event QMP exit failed")
        report_rows = (button, sync) + rows[pos:]
        consumed, generation = _require_extended_report(
            report_rows, 0, True, None, expected_adb_addr, expected_adb_handler)
        pos += consumed - 2
        enter, pos = _take_native(rows, pos, "qmp_enter_screendump")
        if _json_object(enter.argument("json")) != frame_request["arguments"]:
            raise SimpletraceEvidenceError("native screendump JSON differs from outbound request")
        exit_row, pos = _take_native(rows, pos, "qmp_exit_screendump")
        if exit_row.argument("succeeded") != 1 or exit_row.argument("result") != "{}":
            raise SimpletraceEvidenceError("screendump QMP exit failed")
        matches.append((start, pos, generation))
    if len(matches) != 1:
        raise SimpletraceEvidenceError("native held-menu transaction is absent or ambiguous")
    return QmpBoundInputFrameReceipt(
        "AUTHENTIC", _sha256(trace_data), _sha256(schema_data), expected_pid,
        input_request["id"], frame_id, frame_step, matches[0][2])


def _take_native(rows, pos, name):
    if pos >= len(rows) or rows[pos].name != name:
        raise SimpletraceEvidenceError(f"expected native {name}")
    return rows[pos], pos + 1


def _json_object(value):
    try:
        parsed = json.loads(value)
    except (TypeError, json.JSONDecodeError) as exc:
        raise SimpletraceEvidenceError("QMP trace JSON is invalid") from exc
    if not isinstance(parsed, dict):
        raise SimpletraceEvidenceError("QMP trace JSON is not an object")
    return parsed
