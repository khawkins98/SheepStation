"""Fail-closed evidence for one QEMU held-button lifecycle.

ADB ``READREG 0`` alone is only DEVICE_POLLED: CUDA autopoll invokes it and
QEMU logs its output buffer even for an empty poll.  Guest consumption is
admitted only when one QEMU log-backend sequence contains the complete
nonempty CUDA packet and matching ``cuda_data_recv`` TIP/TACK handshakes.
Never merge streams or sort timestamps to construct this ledger.  The current
oracle environment measured QEMU 11.0.2; that is not a portable constant.
Callers must preregister the exact QEMU build and trace schema separately from
the guest System/ROM identity.
"""
from dataclasses import dataclass
import re


class InputConsumerEvidenceError(ValueError):
    pass


@dataclass(frozen=True)
class ConsumerLedgerEvent:
    ordinal: int
    kind: str
    action_id: str
    plan_sha256: str
    nonce: str
    pid: int
    start_token: str
    epoch: int
    qemu_sha256: str
    qemu_version: str
    machine: str
    adb_mouse_count: int
    adb_handler: int
    trace_backend: str
    trace_stream_id: str
    trace_schema_sha256: str
    guest_system_version: str
    guest_rom_sha256: str
    frame_normalized_sha256: str | None = None
    reviewed_region: tuple[int, int, int, int] | None = None
    region_sha256: str | None = None
    qmp_command_id: str | None = None
    qmp_frame_path: str | None = None
    button_down: bool | None = None
    adb_reg: int | None = None
    adb_olen: int | None = None
    adb_byte0: int | None = None
    adb_byte1: int | None = None
    packet_length: int | None = None
    packet_index: int | None = None
    packet_byte: int | None = None


@dataclass(frozen=True)
class HeldMenuConsumerEvidence:
    action_id: str
    nonce: str
    pid: int
    start_token: str
    epoch: int
    reviewed_region: tuple[int, int, int, int]
    before_region_sha256: str
    held_region_sha256: str
    after_region_sha256: str
    guest_consumed_down_report: bool
    guest_consumed_up_report: bool

    @property
    def proves_guest_report_consumption(self):
        return self.guest_consumed_down_report and self.guest_consumed_up_report

    @property
    def proves_general_input_health(self):
        return False


_SHA = re.compile(r"\A[0-9a-f]{64}\Z")


def _take(rows, pos, kind):
    if pos >= len(rows) or rows[pos].kind != kind:
        raise InputConsumerEvidenceError(f"expected {kind} in QEMU-native sequence")
    return rows[pos], pos + 1


def _report(rows, pos, down):
    button, pos = _take(rows, pos, "input-button")
    if button.button_down is not down:
        raise InputConsumerEvidenceError("button lifecycle has wrong polarity")
    _, pos = _take(rows, pos, "input-sync")
    read, pos = _take(rows, pos, "adb-read")
    if (read.adb_reg, read.adb_olen) != (0, 2) or None in (read.adb_byte0, read.adb_byte1):
        raise InputConsumerEvidenceError("ADB read is not a complete nonempty reg-0 report")
    if (((read.adb_byte0 & 0x80) == 0) != down):
        raise InputConsumerEvidenceError("ADB report carries the wrong button state")
    start, pos = _take(rows, pos, "cuda-packet-send")
    length = start.packet_length
    if length is None or not 2 <= length <= 16:
        raise InputConsumerEvidenceError("CUDA packet length is not bounded and complete")
    sent, received = [], []
    for index in range(length):
        row, pos = _take(rows, pos, "cuda-packet-send-data")
        if row.packet_index != index or row.packet_byte is None:
            raise InputConsumerEvidenceError("CUDA send payload is incomplete or unordered")
        sent.append(row.packet_byte)
    for index in range(length):
        row, pos = _take(rows, pos, "cuda-data-recv")
        if row.packet_index != index or row.packet_byte is None:
            raise InputConsumerEvidenceError("guest CUDA handshakes are incomplete or unordered")
        received.append(row.packet_byte)
    if sent != received:
        raise InputConsumerEvidenceError("guest CUDA handshakes do not match sent packet")
    if sent[-2:] != [read.adb_byte0, read.adb_byte1]:
        raise InputConsumerEvidenceError("CUDA payload does not match ADB report")
    return pos


def verify_held_menu_consumer(events, *, action_id, preregistered_plan_sha256,
                              preregistered_qemu_sha256,
                              preregistered_qemu_version,
                              preregistered_machine,
                              preregistered_trace_schema_sha256,
                              preregistered_guest_system_version,
                              preregistered_guest_rom_sha256):
    rows = tuple(events)
    if not rows:
        raise InputConsumerEvidenceError("consumer ledger is empty")
    if any(r.action_id != action_id for r in rows):
        raise InputConsumerEvidenceError("consumer ledger mixes action identities")
    if not _SHA.match(preregistered_plan_sha256) or any(
            r.plan_sha256 != preregistered_plan_sha256 for r in rows):
        raise InputConsumerEvidenceError("consumer ledger is not bound to preregistered plan")
    identity = (rows[0].nonce, rows[0].pid, rows[0].start_token, rows[0].epoch)
    if any((r.nonce, r.pid, r.start_token, r.epoch) != identity for r in rows):
        raise InputConsumerEvidenceError("consumer ledger crosses process or guest epoch")
    authority = (rows[0].qemu_sha256, rows[0].qemu_version, rows[0].machine,
                 rows[0].adb_mouse_count, rows[0].adb_handler,
                 rows[0].trace_backend, rows[0].trace_stream_id,
                 rows[0].trace_schema_sha256, rows[0].guest_system_version,
                 rows[0].guest_rom_sha256)
    if any((r.qemu_sha256, r.qemu_version, r.machine, r.adb_mouse_count,
            r.adb_handler, r.trace_backend, r.trace_stream_id,
            r.trace_schema_sha256, r.guest_system_version,
            r.guest_rom_sha256) != authority for r in rows):
        raise InputConsumerEvidenceError("consumer ledger mixes QEMU authorities")
    expected = (preregistered_qemu_sha256, preregistered_qemu_version,
                preregistered_machine, preregistered_trace_schema_sha256,
                preregistered_guest_system_version,
                preregistered_guest_rom_sha256)
    if (authority[0], authority[1], authority[2], authority[7],
            authority[8], authority[9]) != expected:
        raise InputConsumerEvidenceError(
            "QEMU build/schema or guest System/ROM differs from preregistration")
    if (not _SHA.match(authority[0]) or not authority[1] or
            not authority[2] or authority[3] != 1 or
            authority[4] not in (1, 2) or authority[5] != "log" or
            not authority[6] or not _SHA.match(authority[7]) or
            not authority[8] or not _SHA.match(authority[9])):
        raise InputConsumerEvidenceError(
            "QEMU topology, handler, native backend, or identity is not admitted")
    seq = [r.ordinal for r in rows]
    if len(seq) != len(set(seq)) or seq != sorted(seq):
        raise InputConsumerEvidenceError("ledger is not one increasing native sequence")

    pos = 0
    before, pos = _take(rows, pos, "frame-before")
    pos = _report(rows, pos, True)
    held, pos = _take(rows, pos, "frame-held")
    pos = _report(rows, pos, False)
    after, pos = _take(rows, pos, "frame-after")
    if pos != len(rows):
        raise InputConsumerEvidenceError("consumer ledger has extra or ambiguous events")

    frames, region = (before, held, after), before.reviewed_region
    if region is None or any(r.reviewed_region != region for r in frames):
        raise InputConsumerEvidenceError("frames do not share one reviewed semantic region")
    left, top, right, bottom = region
    if not (0 <= left < right and 0 <= top < bottom):
        raise InputConsumerEvidenceError("reviewed semantic region is malformed")
    if len({r.qmp_command_id for r in frames}) != 3 or any(
            not r.qmp_command_id or not r.qmp_frame_path for r in frames):
        raise InputConsumerEvidenceError("frames lack unique QMP response identity/path")
    if any(not _SHA.match(r.frame_normalized_sha256 or "") or
           not _SHA.match(r.region_sha256 or "") for r in frames):
        raise InputConsumerEvidenceError("frame or region hash is missing or malformed")
    if held.region_sha256 == before.region_sha256:
        raise InputConsumerEvidenceError("held action produced no framebuffer transition")
    if after.region_sha256 != before.region_sha256:
        raise InputConsumerEvidenceError("menu region did not restore after release")
    return HeldMenuConsumerEvidence(action_id, *identity, region,
                                    before.region_sha256, held.region_sha256,
                                    after.region_sha256, True, True)
