#!/usr/bin/env python3
"""Event Manager ordering compatibility probe spec, model, and checks (Issue #205 Section 9A).

Kept in its own module and hooked cleanly into ``api_compat.py`` so probe-specific
Event Manager constants, analytic transcript verification, and synthesis stay isolated
from QuickDraw, Sound Manager, and sibling Wave 3B pilots.
"""
from __future__ import annotations

from dataclasses import dataclass
import functools
import hashlib
import struct
from typing import Any, Callable

EVENTMGR_PROBE_ID = "evt-mgr-ordering-mask-v1"
CAPTURE_SCHEMA = "api-compat-capture-v1"
PROBE_SCHEMA = "api-compat-probe-v1"

# Leaf-scoped patterns so protected Event Manager observations can never be normalized,
# while allowlisted volatile fields (elapsed_ticks, qel*_addr) remain legal.
PROTECTED_PATTERNS: tuple[str, ...] = (
    "*.empty_avail",
    "*.post_errs",
    "*.selective_post_errs",
    "*qel_valid",
    "*.peek*",
    "*.masked_peek_*",
    "*.dequeue_*",
    "*.allowed_dequeue_*",
    "*.restored_dequeue_*",
    "*.app1_absent_after_dequeue",
    "*.post_drain_empty",
    "*.survivor_*",
    "*.selective_flush_*",
    "*.payload_bytes",
    "*.slot_count",
    "*.transcript_sha256",
)


@dataclass(frozen=True)
class EventMgrProbeSpec:
    probe_id: str
    input_seed: int
    guard_bytes: int
    slot_count: int
    slot_bytes: int
    dump_row_bytes: int
    # Canonical 21 transcript slots: (case_id, step_id, what, modifiers, message, err, flags)
    expected_slots: tuple[tuple[int, int, int, int, int, int, int], ...]
    expected_exact: tuple[tuple[str, str], ...]
    route_contract_version: int = 1
    required_routes: tuple[str, ...] = (
        "hardware-ppc-922",
        "sheepstation-guest-fallback",
    )
    route_contract_note: str = (
        "guest-only pilot: stock guest Event Manager; "
        "no host-native accelerated Event Manager route"
    )

    @property
    def payload_bytes(self) -> int:
        return self.slot_count * self.slot_bytes


_EXPECTED_SLOTS: tuple[tuple[int, int, int, int, int, int, int], ...] = (
    # Case 1: fifo_peek_dequeue (flags=0x0001)
    (1, 0, 3, 0x0000, 0x00000041, 0, 1),
    (1, 1, 4, 0x0000, 0x00000142, 0, 1),
    (1, 2, 5, 0x0000, 0x00000243, 0, 1),
    (1, 3, 12, 0x0000, 0x41505031, 0, 1),
    (1, 4, 13, 0x0000, 0x41505032, 0, 1),
    # Case 2: mask_filtering (flags=0x0001)
    (2, 0, 12, 0x0000, 0x4D313031, 0, 1),
    (2, 1, 4, 0x0000, 0x00001142, 0, 1),
    (2, 2, 13, 0x0000, 0x4D323032, 0, 1),
    (2, 3, 3, 0x0000, 0x00001041, 0, 1),
    (2, 4, 3, 0x0000, 0x00001243, 0, 1),
    # Case 3: modifier_and_flush_stop (stopMask survivors flags=0x0003, selective flush flags=0x0001)
    (3, 0, 12, 0x1180, 0x53544F50, 0, 3),
    (3, 1, 3, 0x0A80, 0x00002243, 0, 3),
    (3, 2, 13, 0x1280, 0x4B454550, 0, 3),
    (3, 3, 13, 0x0000, 0x53555256, 0, 1),
    (3, 4, 4, 0x0000, 0x00003246, 0, 1),
    # Case 4: mask_oserr (blocked evtNotEnb=1 flags=0x0002, allowed/restored dequeued flags=0x0001)
    (4, 0, 12, 0x0000, 0x424C4B31, 1, 2),
    (4, 1, 4, 0x0000, 0x00004042, 1, 2),
    (4, 2, 3, 0x0000, 0x00004141, 0, 1),
    (4, 3, 13, 0x0000, 0x4F4B3232, 0, 1),
    (4, 4, 12, 0x0000, 0x52535431, 0, 1),
    (4, 5, 4, 0x0000, 0x00004242, 0, 1),
)

_EXPECTED_EXACT: tuple[tuple[str, str], ...] = (
    ("case.fifo_peek_dequeue.empty_avail", "0"),
    ("case.fifo_peek_dequeue.post_errs", "0,0,0,0,0"),
    ("case.fifo_peek_dequeue.ppost_qel_valid", "1"),
    ("case.fifo_peek_dequeue.peek1_ret", "1"),
    ("case.fifo_peek_dequeue.peek1_event", "3:0x00000041"),
    ("case.fifo_peek_dequeue.peek2_ret", "1"),
    ("case.fifo_peek_dequeue.peek2_event", "3:0x00000041"),
    ("case.fifo_peek_dequeue.peek_non_destructive", "1"),
    ("case.fifo_peek_dequeue.peek_match_count", "5"),
    ("case.fifo_peek_dequeue.dequeue_count", "5"),
    ("case.fifo_peek_dequeue.dequeue_order", "3:0x00000041,4:0x00000142,5:0x00000243,12:0x41505031,13:0x41505032"),
    ("case.fifo_peek_dequeue.post_drain_empty", "1"),
    ("case.mask_filtering.post_errs", "0,0,0,0,0"),
    ("case.mask_filtering.masked_peek_app2", "1:13:0x4d323032"),
    ("case.mask_filtering.app1_absent_after_dequeue", "1"),
    ("case.mask_filtering.dequeue_count", "5"),
    ("case.mask_filtering.dequeue_order", "12:0x4d313031,4:0x00001142,13:0x4d323032,3:0x00001041,3:0x00001243"),
    ("case.mask_filtering.post_drain_empty", "1"),
    ("case.modifier_and_flush_stop.post_errs", "0,0,0,0,0"),
    ("case.modifier_and_flush_stop.survivor_count", "3"),
    ("case.modifier_and_flush_stop.survivor_order", "12:0x53544f50:0x1180,3:0x00002243:0x0a80,13:0x4b454550:0x1280"),
    ("case.modifier_and_flush_stop.peek_modifiers_match", "1"),
    ("case.modifier_and_flush_stop.selective_post_errs", "0,0,0,0"),
    ("case.modifier_and_flush_stop.selective_flush_count", "2"),
    ("case.modifier_and_flush_stop.selective_flush_order", "13:0x53555256,4:0x00003246"),
    ("case.modifier_and_flush_stop.post_drain_empty", "1"),
    ("case.mask_oserr.blocked_app1_err", "1"),
    ("case.mask_oserr.blocked_keyup_err", "1"),
    ("case.mask_oserr.allowed_keydown_err", "0"),
    ("case.mask_oserr.allowed_app2_err", "0"),
    ("case.mask_oserr.allowed_dequeue_count", "2"),
    ("case.mask_oserr.allowed_dequeue_order", "3:0x00004141,13:0x4f4b3232"),
    ("case.mask_oserr.restored_app1_err", "0"),
    ("case.mask_oserr.restored_keyup_err", "0"),
    ("case.mask_oserr.restored_qel_valid", "1"),
    ("case.mask_oserr.restored_dequeue_count", "2"),
    ("case.mask_oserr.restored_dequeue_order", "12:0x52535431,4:0x00004242"),
    ("case.mask_oserr.post_drain_empty", "1"),
)

# Mirrors api_compat_eventmgr_probe.c constants; test_api_compat_eventmgr.py verifies parity.
EVENTMGR_PROBE_SPECS: dict[str, EventMgrProbeSpec] = {
    EVENTMGR_PROBE_ID: EventMgrProbeSpec(
        probe_id=EVENTMGR_PROBE_ID,
        input_seed=0x5EED0E71,
        guard_bytes=64,
        slot_count=21,
        slot_bytes=16,
        dump_row_bytes=112,
        expected_slots=_EXPECTED_SLOTS,
        expected_exact=_EXPECTED_EXACT,
        route_contract_version=1,
        required_routes=(
            "hardware-ppc-922",
            "sheepstation-guest-fallback",
        ),
        route_contract_note=(
            "guest-only pilot: stock guest Event Manager; "
            "no host-native accelerated Event Manager route"
        ),
    )
}

REQUIRED_EVENTMGR_FIELDS: tuple[str, ...] = (
    "case_count",
    *(k for k, _ in _EXPECTED_EXACT),
    "case.transcript.payload_bytes",
    "case.transcript.guard_bytes",
    "case.transcript.slot_count",
    "case.transcript.head_guard_sha256",
    "case.transcript.transcript_sha256",
    "case.transcript.tail_guard_sha256",
)


def sentinel_byte(offset: int) -> int:
    return ((offset * 0x9D) ^ 0xC3) & 0xFF


@functools.lru_cache(maxsize=None)
def model_transcript_buffer(spec: EventMgrProbeSpec) -> bytes:
    """Expected [64B head guard][336B big-endian event transcript][64B tail guard]."""
    g = spec.guard_bytes
    payload = b"".join(struct.pack(">HHHHIhH", *slot) for slot in spec.expected_slots)
    assert len(payload) == spec.payload_bytes
    head = bytes(sentinel_byte(i) for i in range(g))
    tail = bytes(sentinel_byte(g + spec.payload_bytes + i) for i in range(g))
    return head + payload + tail


def classify_regions(
    spec: EventMgrProbeSpec, buf: bytes, *, error_cls: type[Exception] = ValueError
) -> dict[str, bytes]:
    g = spec.guard_bytes
    want = g + spec.payload_bytes + g
    if len(buf) != want:
        raise error_cls(f"transcript: dump has {len(buf)} bytes, expected {want}")
    return {
        "head_guard": buf[:g],
        "transcript": buf[g : g + spec.payload_bytes],
        "tail_guard": buf[g + spec.payload_bytes :],
    }


def region_digests(
    spec: EventMgrProbeSpec, buf: bytes, *, error_cls: type[Exception] = ValueError
) -> dict[str, str]:
    return {
        f"{name}_sha256": hashlib.sha256(data).hexdigest()
        for name, data in classify_regions(spec, buf, error_cls=error_cls).items()
    }


def _buf_to_dump(spec: EventMgrProbeSpec, buf: bytes) -> dict[str, Any]:
    g = spec.guard_bytes
    rows = [buf[:g].hex()]
    payload = buf[g : g + spec.payload_bytes]
    for pos in range(0, len(payload), spec.dump_row_bytes):
        rows.append(payload[pos : pos + spec.dump_row_bytes].hex())
    return {"rows": rows, "tail": buf[g + spec.payload_bytes :].hex()}


def _write_transcript_fields(probe: dict[str, str], spec: EventMgrProbeSpec, buf: bytes) -> None:
    p = "case.transcript."
    regions = classify_regions(spec, buf)
    model = classify_regions(spec, model_transcript_buffer(spec))
    probe[p + "payload_bytes"] = str(spec.payload_bytes)
    probe[p + "guard_bytes"] = str(spec.guard_bytes)
    probe[p + "slot_count"] = str(spec.slot_count)
    for k, v in region_digests(spec, buf).items():
        probe[p + k] = v

    def changed(a: bytes, b: bytes) -> int:
        return sum(1 for x, y in zip(a, b) if x != y)

    probe[p + "self_head_guard_changed_bytes"] = str(changed(regions["head_guard"], model["head_guard"]))
    probe[p + "self_tail_guard_changed_bytes"] = str(changed(regions["tail_guard"], model["tail_guard"]))


def synthesize_capture(
    profile: str,
    probe_id: str = EVENTMGR_PROBE_ID,
    *,
    environment: dict[str, str] | None = None,
) -> dict[str, Any]:
    spec = EVENTMGR_PROBE_SPECS[probe_id]
    probe: dict[str, str] = {
        "schema": PROBE_SCHEMA,
        "probe_id": spec.probe_id,
        "probe_sha256": "0" * 64,
        "input_seed": f"0x{spec.input_seed:08x}",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "vm_state": "on",
        "extensions": "count:1,sha256:" + "1" * 64,
        "display_pixel_format": "32bpp/type16/cmp3x8",
        "machine_model": "PowerMac3,1",
        "video_model": "SheepStation,Display",
        "active_route": profile,
        "route_basis": "synthetic",
        "declared_route": profile,
        "case_count": "4",
        "case.fifo_peek_dequeue.qel1_addr": "0x11001000",
        "case.fifo_peek_dequeue.qel3_addr": "0x11001040",
        "case.fifo_peek_dequeue.elapsed_ticks": "1",
        "case.mask_filtering.elapsed_ticks": "1",
        "case.modifier_and_flush_stop.qel_stop_addr": "0x11001080",
        "case.modifier_and_flush_stop.elapsed_ticks": "1",
        "case.mask_oserr.qel_restored_addr": "0x110010c0",
        "case.mask_oserr.elapsed_ticks": "1",
    }
    for k, v in spec.expected_exact:
        probe[k] = v
    probe.update(environment or {})
    buf = model_transcript_buffer(spec)
    _write_transcript_fields(probe, spec, buf)
    dumps = {"transcript": _buf_to_dump(spec, buf)}
    probe["ticks_end"] = "1005"
    probe["self_check"] = "pass"
    probe["probe_status"] = "complete"
    return {"schema": CAPTURE_SCHEMA, "profile": profile, "probe": probe, "dumps": dumps, "host": {}}


def mutate_capture_byte(
    out: dict[str, Any],
    case_name: str,
    region: str,
    index: int = 0,
    *,
    keep_probe_digests: bool = False,
    dump_bytes_fn: Callable[[dict[str, Any], str], bytes],
) -> dict[str, Any]:
    if case_name != "transcript":
        raise ValueError(f"unknown eventmgr dump case: {case_name}")
    spec = EVENTMGR_PROBE_SPECS[out["probe"]["probe_id"]]
    buf = bytearray(dump_bytes_fn(out, "transcript"))
    g = spec.guard_bytes
    if region == "head_guard":
        offsets = list(range(0, g))
    elif region == "transcript":
        offsets = list(range(g, g + spec.payload_bytes))
    elif region == "tail_guard":
        offsets = list(range(g + spec.payload_bytes, len(buf)))
    else:
        raise ValueError(f"unknown eventmgr region: {region}")
    target = offsets[index % len(offsets)]
    buf[target] ^= 0x01
    out["dumps"]["transcript"] = _buf_to_dump(spec, bytes(buf))
    if not keep_probe_digests:
        _write_transcript_fields(out["probe"], spec, bytes(buf))
    return out


def check_eventmgr_capture(
    capture: dict[str, Any],
    spec: EventMgrProbeSpec,
    *,
    profile: str,
    hardware_profile: str,
    bad: Callable[..., None],
    dump_bytes_fn: Callable[[dict[str, Any], str], bytes],
    first_difference_fn: Callable[[bytes, bytes], int | None],
    capture_error_cls: type[Exception],
) -> None:
    probe = capture.get("probe", {})
    hw_advisory = profile == hardware_profile
    for key in REQUIRED_EVENTMGR_FIELDS:
        if probe.get(key) in (None, ""):
            bad("MISSING_PROVENANCE", key, "required eventmgr probe field absent")

    pinned_layout = {
        "case_count": "4",
        "case.transcript.payload_bytes": str(spec.payload_bytes),
        "case.transcript.guard_bytes": str(spec.guard_bytes),
        "case.transcript.slot_count": str(spec.slot_count),
    }
    for key, want in pinned_layout.items():
        if key in probe and probe.get(key) != want:
            bad("LAYOUT_MISMATCH", key, f"value={probe.get(key)!r} pinned={want!r}")

    try:
        buf = dump_bytes_fn(capture, "transcript")
        recomputed = region_digests(spec, buf, error_cls=capture_error_cls)
    except capture_error_cls as exc:
        bad("DUMP_INVALID", "dump.transcript", str(exc))
    else:
        for key, digest in recomputed.items():
            fld = f"case.transcript.{key}"
            if probe.get(fld) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    fld,
                    f"probe reported {probe.get(fld)} but dump hashes to {digest}",
                )
        model = model_transcript_buffer(spec)
        if buf != model:
            off = first_difference_fn(buf, model)
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                "dump.transcript",
                f"first differing byte offset={off} observed=0x{buf[off]:02x} model=0x{model[off]:02x}",
                advisory=hw_advisory,
            )

    for key, want in spec.expected_exact:
        obs = probe.get(key)
        if obs is not None and obs != want:
            bad("MODEL_MISMATCH", key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)
