#!/usr/bin/env python3
"""Mac OS 9 API compatibility comparator (issue #205 Section 9 Workstream A pilot).

Compares captures of the trap-free ``ApiCompatProbe`` (``SheepShaver/tools/api-compat-probe``)
across three strictly separated stores under one root:

    references/hardware-ppc-922/            physical PowerPC Mac OS 9.2.2 only (attested)
    observations/sheepstation-guest-fallback/
    observations/sheepstation-accelerated/

Rules this module enforces (see README.md):

* Every compared field must match exactly unless the field is on the explicit
  normalization allowlist (``normalization.json``: timestamps, heap base pointers,
  lease/boot identifiers). The allowlist may never name a protected field (pixel
  digests, guard or padding bytes, error codes, dumps); loading one that does fails.
* Every remaining difference must be explained by a difference-catalogue entry keyed by
  ``(probe_id, profile, baseline, field)``; otherwise it is ``UNEXPLAINED_DIFF``.
* A catalogue entry whose recorded difference no longer reproduces is ``STALE_EXCEPTION``.
* A missing hardware reference is reported as ``hardware_ppc_922=UNMEASURED``; it is
  never rendered as ``PASS`` or as zero differences.
* Each capture is first checked on its own: probe-reported digests must equal digests
  recomputed from the raw dump, the layout must equal the pinned spec, the observed
  route must equal both the store it sits in and any route the harness declared, and the
  destination is checked against the analytic srcCopy model (``MODEL_MISMATCH`` is a
  hard error for emulator observations and advisory for ``hardware-ppc-922`` so physical
  hardware remains the reference).
"""
from __future__ import annotations

import argparse
import copy
import fnmatch
import functools
import hashlib
import json
import sys
from dataclasses import dataclass, field as dc_field
from pathlib import Path
from typing import Any, Iterable

HERE = Path(__file__).resolve().parent
DEFAULT_ROOT = HERE
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import eventmgr_compat  # noqa: E402
import filemgr_compat  # noqa: E402
import gl_compat  # noqa: E402

CAPTURE_SCHEMA = "api-compat-capture-v1"
PROBE_SCHEMA = "api-compat-probe-v1"
CATALOGUE_SCHEMA = "api-compat-difference-catalogue-v1"
NORMALIZATION_SCHEMA = "api-compat-normalization-v1"

QD_PROBE_ID = "qd-srccopy-clipped-padded-v1"
SOUND_PROBE_ID = "snd-mgr-channel-callback-v1"
FILEMGR_PROBE_ID = filemgr_compat.FILEMGR_PROBE_ID
GL_PROBE_ID = gl_compat.GL_PROBE_ID
GL_PROBE_SPECS = gl_compat.GL_PROBE_SPECS
RENDERER_IDENTITY_FIELDS = gl_compat.RENDERER_IDENTITY_FIELDS
EVENTMGR_PROBE_ID = eventmgr_compat.EVENTMGR_PROBE_ID

HARDWARE = "hardware-ppc-922"
FALLBACK = "sheepstation-guest-fallback"
ACCELERATED = "sheepstation-accelerated"
PROFILES = (HARDWARE, FALLBACK, ACCELERATED)
STORE_DIRS = {
    HARDWARE: Path("references") / HARDWARE,
    FALLBACK: Path("observations") / FALLBACK,
    ACCELERATED: Path("observations") / ACCELERATED,
}

# Verdicts.
MATCH = "MATCH"
EXPLAINED_DIFF = "EXPLAINED_DIFF"
OPEN_DIFF = "OPEN_DIFF"
UNEXPLAINED_DIFF = "UNEXPLAINED_DIFF"
STALE_EXCEPTION = "STALE_EXCEPTION"
UNMEASURED = "UNMEASURED"
FAILING_VERDICTS = frozenset({UNEXPLAINED_DIFF, STALE_EXCEPTION, OPEN_DIFF})

CATALOGUE_REQUIRED = (
    "probe_id",
    "profile",
    "field",
    "baseline",
    "expected",
    "observed",
    "evidence",
    "rationale",
    "review_trigger",
    "status",
)
CATALOGUE_STATUSES = frozenset({"accepted", "open"})

# Fields that no normalization may ever touch: a pixel, guard, padding or PCM digest,
# callback order, error code, format parameter or raw dump is the measurement itself.
PROTECTED_PATTERNS = (
    "*sha256*",
    "*digest*",
    "*guard*",
    "*padding*",
    "*qd_error*",
    "*roi*",
    "*self_*",
    "*callback*",
    "*_err",
    "*format*",
    "*snd_mgr_version*",
    "*gestalt_sound*",
    "*timed_out*",
    "*status_busy*",
    "*status_paused*",
    "*pcm_bytes*",
    "dump.*",
    "probe_id",
    "input_seed",
    "probe_status",
    "self_check",
) + filemgr_compat.FILEMGR_PROTECTED_PATTERNS + gl_compat.GL_PROTECTED_PATTERNS + eventmgr_compat.PROTECTED_PATTERNS

# The comparison axis itself: these name which route ran, so they differ between stores
# by construction. They are validated against the store instead of being compared.
AXIS_FIELDS = frozenset({"active_route", "route_basis", "declared_route"})

REQUIRED_PROVENANCE = (
    "probe_id",
    "probe_sha256",
    "input_seed",
    "gestalt_machine",
    "os_version",
    "rom_version",
    "vm_state",
    "extensions",
    "display_pixel_format",
    "active_route",
)
REQUIRED_CASE_FIELDS = (
    "qd_error",
    "roi_sha256",
    "padding_sha256",
    "border_guard_sha256",
    "tail_guard_sha256",
)

# Hosts that only an emulator capture carries. A reference carrying any of them is an
# emulator capture filed in the hardware store.
EMULATOR_HOST_KEYS = frozenset(
    {
        "binary_sha256",
        "binary_build_id",
        "emulator",
        "boot_sig",
        "lease_token",
        "fastpath",
        "qd2d",
        "audio_out",
        "opengl_spike",
    }
)
ATTESTATION_REQUIRED = ("operator", "machine", "captured_on", "medium")


@dataclass(frozen=True)
class CaseSpec:
    name: str
    width: int
    height: int
    row_bytes: int
    clip: tuple[int, int, int, int]  # top, left, bottom, right
    dst: tuple[int, int, int, int]
    src_left: int
    src_top: int

    @property
    def src_rect(self) -> tuple[int, int, int, int]:
        h = self.dst[2] - self.dst[0]
        w = self.dst[3] - self.dst[1]
        return (self.src_top, self.src_left, self.src_top + h, self.src_left + w)

    @property
    def roi(self) -> tuple[int, int, int, int]:
        return (
            max(self.clip[0], self.dst[0], 0),
            max(self.clip[1], self.dst[1], 0),
            min(self.clip[2], self.dst[2], self.height),
            min(self.clip[3], self.dst[3], self.width),
        )


@dataclass(frozen=True)
class ProbeSpec:
    probe_id: str
    input_seed: int
    src_w: int
    src_h: int
    tail_guard: int
    cases: tuple[CaseSpec, ...]


# Mirrors kCases in api_compat_probe.c; test_api_compat.py parses the C table to keep
# them identical.
PROBE_SPECS: dict[str, ProbeSpec] = {
    "qd-srccopy-clipped-padded-v1": ProbeSpec(
        probe_id="qd-srccopy-clipped-padded-v1",
        input_seed=0x5EED0205,
        src_w=112,
        src_h=64,
        tail_guard=64,
        cases=(
            CaseSpec("aligned", 80, 40, 336, (8, 8, 32, 72), (4, 4, 36, 76), 5, 3),
            CaseSpec("unaligned", 77, 41, 314, (5, 3, 37, 71), (1, 1, 40, 76), 13, 7),
            CaseSpec("clip_edge", 96, 48, 400, (7, 13, 41, 85), (0, 0, 48, 96), 9, 11),
        ),
    )
}


@dataclass(frozen=True)
class SoundBufferSpec:
    name: str
    kind: str  # "pcm16_stereo" | "pcm8_mono" | "pcm8_flush"
    frames: int
    channels: int
    sample_bits: int
    sample_rate_hz: int
    encode: str  # "extSH" | "stdSH"
    format_str: str
    pcm_bytes: int
    guard_bytes: int
    dump_row_bytes: int


@dataclass(frozen=True)
class SoundProbeSpec:
    probe_id: str
    input_seed: int
    guard_bytes: int
    dump_row_bytes: int
    buffers: tuple[SoundBufferSpec, ...]
    seq_expected_callbacks: str
    seq_expected_count: int
    flush_expected_callbacks: str
    flush_expected_count: int


# Mirrors api_compat_sound_probe.c constants; test_api_compat.py verifies parity.
SOUND_PROBE_SPECS: dict[str, SoundProbeSpec] = {
    SOUND_PROBE_ID: SoundProbeSpec(
        probe_id=SOUND_PROBE_ID,
        input_seed=0x5EED500D,
        guard_bytes=64,
        dump_row_bytes=256,
        buffers=(
            SoundBufferSpec(
                name="pcm16_stereo",
                kind="pcm16_stereo",
                frames=1024,
                channels=2,
                sample_bits=16,
                sample_rate_hz=22050,
                encode="extSH",
                format_str="extSH/22050Hz/2ch/16bit/1024f",
                pcm_bytes=4096,
                guard_bytes=64,
                dump_row_bytes=256,
            ),
            SoundBufferSpec(
                name="pcm8_mono",
                kind="pcm8_mono",
                frames=1024,
                channels=1,
                sample_bits=8,
                sample_rate_hz=22050,
                encode="stdSH",
                format_str="stdSH/22050Hz/1ch/8bit/1024f",
                pcm_bytes=1024,
                guard_bytes=64,
                dump_row_bytes=256,
            ),
            SoundBufferSpec(
                name="pcm8_flush",
                kind="pcm8_flush",
                frames=8192,
                channels=1,
                sample_bits=8,
                sample_rate_hz=22050,
                encode="stdSH",
                format_str="stdSH/22050Hz/1ch/8bit/8192f",
                pcm_bytes=8192,
                guard_bytes=64,
                dump_row_bytes=256,
            ),
        ),
        seq_expected_callbacks=(
            "13:0x1001:0x534e4431:1,13:0x1002:0x534e4432:1,"
            "13:0x1003:0x534e4433:1,13:0x1004:0x534e4434:1"
        ),
        seq_expected_count=4,
        flush_expected_callbacks="13:0x2002:0x51554954:1",
        flush_expected_count=1,
    )
}

FILEMGR_PROBE_SPECS = filemgr_compat.FILEMGR_PROBE_SPECS
EVENTMGR_PROBE_SPECS = eventmgr_compat.EVENTMGR_PROBE_SPECS
ALL_PROBE_IDS: tuple[str, ...] = (
    tuple(PROBE_SPECS)
    + tuple(SOUND_PROBE_SPECS)
    + tuple(FILEMGR_PROBE_SPECS)
    + tuple(GL_PROBE_SPECS)
    + tuple(EVENTMGR_PROBE_SPECS)
)

REQUIRED_SOUND_FIELDS = (
    "snd_mgr_version",
    "gestalt_sound",
    "case_count",
    "case.seq_playback.new_channel_err",
    "case.seq_playback.pcm16_format",
    "case.seq_playback.pcm8_format",
    "case.seq_playback.cmd_cb1_err",
    "case.seq_playback.cmd_buf16_err",
    "case.seq_playback.cmd_cb2_err",
    "case.seq_playback.cmd_buf8_err",
    "case.seq_playback.cmd_cb3_err",
    "case.seq_playback.cmd_cb4_err",
    "case.seq_playback.timed_out",
    "case.seq_playback.status_err",
    "case.seq_playback.status_busy",
    "case.seq_playback.status_paused",
    "case.seq_playback.dispose_err",
    "case.seq_playback.callback_count",
    "case.seq_playback.callback_order",
    "case.flush_quiet.new_channel_err",
    "case.flush_quiet.pcm_format",
    "case.flush_quiet.cmd_buf_err",
    "case.flush_quiet.cmd_flushed_cb_err",
    "case.flush_quiet.cmd_flush_err",
    "case.flush_quiet.cmd_quiet_err",
    "case.flush_quiet.cmd_post_cb_err",
    "case.flush_quiet.timed_out",
    "case.flush_quiet.status_err",
    "case.flush_quiet.status_busy",
    "case.flush_quiet.dispose_err",
    "case.flush_quiet.callback_count",
    "case.flush_quiet.callback_order",
    "case.invalid_calls.bad_synth_err",
    "case.invalid_calls.bad_synth_chan_null",
    "case.invalid_calls.valid_chan_open_err",
    "case.invalid_calls.valid_chan_dispose_err",
    "case.invalid_calls.unknown_info_err",
    "case.invalid_calls.null_chan_cmd_err",
    "case.invalid_calls.null_chan_dispose_err",
)
REQUIRED_SOUND_BUFFER_FIELDS = (
    "pcm_bytes",
    "guard_bytes",
    "pre_pcm_sha256",
    "post_pcm_sha256",
    "head_guard_sha256",
    "tail_guard_sha256",
)


class CaptureError(ValueError):
    """A capture, store, allowlist or catalogue is malformed or contaminated."""


# --------------------------------------------------------------------------- model


def mix32(x: int) -> int:
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def source_pixel(spec: ProbeSpec, x: int, y: int) -> int:
    return mix32(spec.input_seed ^ ((y * spec.src_w + x) & 0xFFFFFFFF)) & 0x00FFFFFF


def sentinel_byte(offset: int) -> int:
    return ((offset * 0x9D) ^ 0xC3) & 0xFF


@functools.lru_cache(maxsize=None)
def model_buffer(spec: ProbeSpec, case: CaseSpec) -> bytes:
    """Expected destination bytes for a 1:1 rectangular-clip srcCopy (Inside Macintosh)."""
    total = case.height * case.row_bytes + spec.tail_guard
    buf = bytearray(sentinel_byte(o) for o in range(total))
    top, left, bottom, right = case.roi
    st, sl = case.src_rect[0], case.src_rect[1]
    for y in range(top, bottom):
        for x in range(left, right):
            v = source_pixel(spec, x - case.dst[1] + sl, y - case.dst[0] + st)
            o = y * case.row_bytes + x * 4
            buf[o : o + 4] = v.to_bytes(4, "big")
    return bytes(buf)


def classify_regions(spec: ProbeSpec, case: CaseSpec, buf: bytes) -> dict[str, bytes]:
    """Split a destination buffer into ROI, row padding, border guard and tail guard bytes."""
    image = case.height * case.row_bytes
    if len(buf) != image + spec.tail_guard:
        raise CaptureError(
            f"case {case.name}: dump has {len(buf)} bytes, expected {image + spec.tail_guard}"
        )
    top, left, bottom, right = case.roi
    roi, pad, guard = bytearray(), bytearray(), bytearray()
    width_bytes = case.width * 4
    for o in range(image):
        y, col = divmod(o, case.row_bytes)
        if col >= width_bytes:
            pad.append(buf[o])
        elif top <= y < bottom and left <= col // 4 < right:
            roi.append(buf[o])
        else:
            guard.append(buf[o])
    return {"roi": bytes(roi), "padding": bytes(pad), "border_guard": bytes(guard), "tail_guard": buf[image:]}


def region_digests(spec: ProbeSpec, case: CaseSpec, buf: bytes) -> dict[str, str]:
    return {
        f"{name}_sha256": hashlib.sha256(data).hexdigest()
        for name, data in classify_regions(spec, case, buf).items()
    }


@functools.lru_cache(maxsize=None)
def sound_model_buffer(spec: SoundProbeSpec, buf_spec: SoundBufferSpec) -> bytes:
    """Expected [head_guard][PCM payload][tail_guard] bytes for the Sound Manager probe."""
    g = buf_spec.guard_bytes
    total = g + buf_spec.pcm_bytes + g
    buf = bytearray(total)
    for i in range(g):
        buf[i] = sentinel_byte(i)
        buf[g + buf_spec.pcm_bytes + i] = sentinel_byte(g + buf_spec.pcm_bytes + i)
    if buf_spec.kind == "pcm16_stereo":
        for frame in range(buf_spec.frames):
            for ch in range(2):
                v = mix32(spec.input_seed ^ (0x16000000 | (frame << 1) | ch))
                sample = ((v & 0x0FFF) - 2048) & 0xFFFF
                off = g + frame * 4 + ch * 2
                buf[off] = (sample >> 8) & 0xFF
                buf[off + 1] = sample & 0xFF
    elif buf_spec.kind == "pcm8_mono":
        for frame in range(buf_spec.frames):
            v = mix32(spec.input_seed ^ (0x08000000 | frame))
            buf[g + frame] = (0x70 + (v & 0x1F)) & 0xFF
    elif buf_spec.kind == "pcm8_flush":
        for frame in range(buf_spec.frames):
            v = mix32(spec.input_seed ^ (0xF1000000 | frame))
            buf[g + frame] = (0x78 + (v & 0x0F)) & 0xFF
    else:
        raise ValueError(f"unknown sound buffer kind: {buf_spec.kind}")
    return bytes(buf)


def sound_classify_regions(buf_spec: SoundBufferSpec, buf: bytes) -> dict[str, bytes]:
    g = buf_spec.guard_bytes
    want = g + buf_spec.pcm_bytes + g
    if len(buf) != want:
        raise CaptureError(f"buffer {buf_spec.name}: dump has {len(buf)} bytes, expected {want}")
    return {
        "head_guard": buf[:g],
        "post_pcm": buf[g : g + buf_spec.pcm_bytes],
        "tail_guard": buf[g + buf_spec.pcm_bytes :],
    }


def sound_region_digests(buf_spec: SoundBufferSpec, buf: bytes) -> dict[str, str]:
    return {
        f"{name}_sha256": hashlib.sha256(data).hexdigest()
        for name, data in sound_classify_regions(buf_spec, buf).items()
    }


def _sound_buf_to_dump(buf_spec: SoundBufferSpec, buf: bytes) -> dict[str, Any]:
    g = buf_spec.guard_bytes
    rows = [buf[:g].hex()]
    pcm = buf[g : g + buf_spec.pcm_bytes]
    step = buf_spec.dump_row_bytes
    for pos in range(0, len(pcm), step):
        rows.append(pcm[pos : pos + step].hex())
    return {"rows": rows, "tail": buf[g + buf_spec.pcm_bytes :].hex()}


def _write_sound_buffer_fields(
    probe: dict[str, str], spec: SoundProbeSpec, buf_spec: SoundBufferSpec, buf: bytes
) -> None:
    p = f"case.{buf_spec.name}."
    regions = sound_classify_regions(buf_spec, buf)
    model = sound_classify_regions(buf_spec, sound_model_buffer(spec, buf_spec))
    probe[p + "pcm_bytes"] = str(buf_spec.pcm_bytes)
    probe[p + "guard_bytes"] = str(buf_spec.guard_bytes)
    digests = sound_region_digests(buf_spec, buf)
    probe.setdefault(p + "pre_pcm_sha256", hashlib.sha256(model["post_pcm"]).hexdigest())
    for k, v in digests.items():
        probe[p + k] = v

    def changed(a: bytes, b: bytes) -> int:
        return sum(1 for x, y in zip(a, b) if x != y)

    probe[p + "self_pcm_changed_bytes"] = str(changed(regions["post_pcm"], model["post_pcm"]))
    probe[p + "self_head_guard_changed_bytes"] = str(changed(regions["head_guard"], model["head_guard"]))
    probe[p + "self_tail_guard_changed_bytes"] = str(changed(regions["tail_guard"], model["tail_guard"]))


def first_difference(a: bytes, b: bytes) -> int | None:
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i
    return None if len(a) == len(b) else min(len(a), len(b))


# ------------------------------------------------------------------- probe output


def parse_probe_text(text: str) -> dict[str, Any]:
    """Parse ``api_compat_probe.txt`` into ``{"probe": {...}, "dumps": {...}}``."""
    probe: dict[str, str] = {}
    dumps: dict[str, dict[str, Any]] = {}
    for raw in text.replace("\r", "\n").splitlines():
        line = raw.strip()
        if not line:
            continue
        key, sep, value = line.partition("=")
        if not sep:
            raise CaptureError(f"malformed probe line: {line[:80]!r}")
        if key.startswith("dump."):
            _, case, row = key.split(".", 2)
            slot = dumps.setdefault(case, {"rows": {}, "tail": None})
            if row == "tail":
                slot["tail"] = value
            elif row.startswith("r") and row[1:].isdigit():
                slot["rows"][int(row[1:])] = value
            else:
                raise CaptureError(f"malformed dump key: {key}")
            continue
        if key in probe and key != "probe_status":
            raise CaptureError(f"duplicate probe field: {key}")
        probe[key] = value
    out_dumps = {}
    for case, slot in dumps.items():
        rows = slot["rows"]
        if sorted(rows) != list(range(len(rows))):
            raise CaptureError(f"case {case}: dump rows are not contiguous")
        if slot["tail"] is None:
            raise CaptureError(f"case {case}: missing tail dump")
        out_dumps[case] = {"rows": [rows[i] for i in range(len(rows))], "tail": slot["tail"]}
    return {"probe": probe, "dumps": out_dumps}


def dump_bytes(capture: dict[str, Any], case: str) -> bytes:
    slot = capture["dumps"].get(case)
    if slot is None:
        raise CaptureError(f"case {case}: no dump")
    try:
        return bytes.fromhex("".join(slot["rows"]) + slot["tail"])
    except ValueError as exc:
        raise CaptureError(f"case {case}: dump is not hex: {exc}") from exc


def render_probe_text(probe: dict[str, str], dumps: dict[str, dict[str, Any]]) -> str:
    """Inverse of :func:`parse_probe_text` (used to build synthetic fixtures)."""
    lines = [f"{k}={v}" for k, v in probe.items() if k != "probe_status"]
    for case, slot in dumps.items():
        lines += [f"dump.{case}.r{i:02d}={row}" for i, row in enumerate(slot["rows"])]
        lines.append(f"dump.{case}.tail={slot['tail']}")
    lines.append(f"probe_status={probe.get('probe_status', 'complete')}")
    return "\n".join(lines) + "\n"


def synthesize_capture(
    profile: str,
    probe_id: str = QD_PROBE_ID,
    *,
    environment: dict[str, str] | None = None,
) -> dict[str, Any]:
    """A capture whose observations equal the analytic model (unit-test fixture)."""
    if probe_id in SOUND_PROBE_SPECS:
        return _synthesize_sound_capture(profile, SOUND_PROBE_SPECS[probe_id], environment=environment)
    if probe_id in FILEMGR_PROBE_SPECS:
        return filemgr_compat.synthesize_filemgr_capture(
            profile, FILEMGR_PROBE_SPECS[probe_id], environment=environment
        )
    if probe_id in GL_PROBE_SPECS:
        return gl_compat.synthesize_gl_capture(
            profile,
            GL_PROBE_SPECS[probe_id],
            capture_schema=CAPTURE_SCHEMA,
            probe_schema=PROBE_SCHEMA,
            environment=environment,
        )
    if probe_id in EVENTMGR_PROBE_SPECS:
        return eventmgr_compat.synthesize_capture(profile, probe_id, environment=environment)
    spec = PROBE_SPECS[probe_id]
    probe: dict[str, str] = {
        "schema": PROBE_SCHEMA,
        "probe_id": probe_id,
        "probe_sha256": "0" * 64,
        "input_seed": f"0x{spec.input_seed:08x}",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "vm_state": "on",
        "extensions": "count:1,sha256:" + "1" * 64,
        "display_pixel_format": "32bpp/type16/cmp3x8",
        "active_route": profile,
        "route_basis": "synthetic",
        "declared_route": profile,
        "case_count": str(len(spec.cases)),
        "src_base_addr": "0x10000000",
    }
    probe.update(environment or {})
    dumps = {}
    for case in spec.cases:
        buf = model_buffer(spec, case)
        _write_case_fields(probe, spec, case, buf)
        probe[f"case.{case.name}.dst_base_addr"] = "0x20000000"
        dumps[case.name] = _buf_to_dump(case, buf)
    probe["ticks_end"] = "1010"
    probe["self_check"] = "pass"
    probe["probe_status"] = "complete"
    return {"schema": CAPTURE_SCHEMA, "profile": profile, "probe": probe, "dumps": dumps, "host": {}}


def _synthesize_sound_capture(
    profile: str,
    spec: SoundProbeSpec,
    *,
    environment: dict[str, str] | None = None,
) -> dict[str, Any]:
    by_name = {b.name: b for b in spec.buffers}
    probe: dict[str, str] = {
        "schema": PROBE_SCHEMA,
        "probe_id": spec.probe_id,
        "probe_sha256": "0" * 64,
        "input_seed": f"0x{spec.input_seed:08x}",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "gestalt_sound": "0x00001fff",
        "snd_mgr_version": "0x03678000",
        "vm_state": "on",
        "extensions": "count:1,sha256:" + "1" * 64,
        "display_pixel_format": "32bpp/type16/cmp3x8",
        "machine_model": "PowerMac3,1",
        "video_model": "SheepStation,Display",
        "active_route": profile,
        "route_basis": "synthetic",
        "declared_route": profile,
        "case_count": "3",
        "case.seq_playback.new_channel_err": "0",
        "case.seq_playback.chan_addr": "0x11000000",
        "case.seq_playback.pcm16_addr": "0x11001000",
        "case.seq_playback.pcm8_addr": "0x11002000",
        "case.seq_playback.pcm16_format": by_name["pcm16_stereo"].format_str,
        "case.seq_playback.pcm8_format": by_name["pcm8_mono"].format_str,
        "case.seq_playback.cmd_cb1_err": "0",
        "case.seq_playback.cmd_buf16_err": "0",
        "case.seq_playback.cmd_cb2_err": "0",
        "case.seq_playback.cmd_buf8_err": "0",
        "case.seq_playback.cmd_cb3_err": "0",
        "case.seq_playback.cmd_cb4_err": "0",
        "case.seq_playback.timed_out": "0",
        "case.seq_playback.elapsed_ticks": "8",
        "case.seq_playback.status_err": "0",
        "case.seq_playback.status_busy": "0",
        "case.seq_playback.status_paused": "0",
        "case.seq_playback.dispose_err": "0",
        "case.seq_playback.callback_count": str(spec.seq_expected_count),
        "case.seq_playback.callback_order": spec.seq_expected_callbacks,
        "case.flush_quiet.new_channel_err": "0",
        "case.flush_quiet.chan_addr": "0x11003000",
        "case.flush_quiet.pcm_flush_addr": "0x11004000",
        "case.flush_quiet.pcm_format": by_name["pcm8_flush"].format_str,
        "case.flush_quiet.cmd_buf_err": "0",
        "case.flush_quiet.cmd_flushed_cb_err": "0",
        "case.flush_quiet.cmd_flush_err": "0",
        "case.flush_quiet.cmd_quiet_err": "0",
        "case.flush_quiet.cmd_post_cb_err": "0",
        "case.flush_quiet.timed_out": "0",
        "case.flush_quiet.elapsed_ticks": "2",
        "case.flush_quiet.status_err": "0",
        "case.flush_quiet.status_busy": "0",
        "case.flush_quiet.dispose_err": "0",
        "case.flush_quiet.callback_count": str(spec.flush_expected_count),
        "case.flush_quiet.callback_order": spec.flush_expected_callbacks,
        "case.invalid_calls.bad_synth_err": "-50",
        "case.invalid_calls.bad_synth_chan_null": "1",
        "case.invalid_calls.valid_chan_open_err": "0",
        "case.invalid_calls.valid_chan_dispose_err": "0",
        "case.invalid_calls.unknown_info_err": "-32767",
        "case.invalid_calls.null_chan_cmd_err": "-205",
        "case.invalid_calls.null_chan_dispose_err": "-205",
    }
    probe.update(environment or {})
    dumps = {}
    for bspec in spec.buffers:
        buf = sound_model_buffer(spec, bspec)
        _write_sound_buffer_fields(probe, spec, bspec, buf)
        dumps[bspec.name] = _sound_buf_to_dump(bspec, buf)
    probe["ticks_end"] = "1020"
    probe["self_check"] = "pass"
    probe["probe_status"] = "complete"
    return {"schema": CAPTURE_SCHEMA, "profile": profile, "probe": probe, "dumps": dumps, "host": {}}


def _buf_to_dump(case: CaseSpec, buf: bytes) -> dict[str, Any]:
    image = case.height * case.row_bytes
    rows = [buf[r * case.row_bytes : (r + 1) * case.row_bytes].hex() for r in range(case.height)]
    return {"rows": rows, "tail": buf[image:].hex()}


def _write_case_fields(probe: dict[str, str], spec: ProbeSpec, case: CaseSpec, buf: bytes) -> None:
    p = f"case.{case.name}."
    regions = classify_regions(spec, case, buf)
    model = classify_regions(spec, case, model_buffer(spec, case))
    probe[p + "width"] = str(case.width)
    probe[p + "height"] = str(case.height)
    probe[p + "row_bytes"] = str(case.row_bytes)
    probe[p + "clip"] = ",".join(map(str, case.clip))
    probe[p + "dst_rect"] = ",".join(map(str, case.dst))
    probe[p + "src_rect"] = ",".join(map(str, case.src_rect))
    probe[p + "roi"] = ",".join(map(str, case.roi))
    probe.setdefault(p + "qd_error", "0")
    probe[p + "roi_pixels"] = str(len(regions["roi"]) // 4)
    probe[p + "padding_bytes"] = str(len(regions["padding"]))
    probe[p + "border_guard_bytes"] = str(len(regions["border_guard"]))
    for name, digest in region_digests(spec, case, buf).items():
        probe[p + name] = digest

    def changed(a: bytes, b: bytes) -> int:
        return sum(1 for x, y in zip(a, b) if x != y)

    probe[p + "self_roi_model_mismatch_bytes"] = str(changed(regions["roi"], model["roi"]))
    probe[p + "self_padding_changed_bytes"] = str(changed(regions["padding"], model["padding"]))
    probe[p + "self_border_guard_changed_bytes"] = str(
        changed(regions["border_guard"], model["border_guard"])
    )
    probe[p + "self_tail_guard_changed_bytes"] = str(changed(regions["tail_guard"], model["tail_guard"]))


def mutate_capture_byte(
    capture: dict[str, Any],
    case_name: str,
    region: str,
    index: int = 0,
    *,
    keep_probe_digests: bool = False,
) -> dict[str, Any]:
    """Flip one byte of ``region`` in the destination dump (negative control).

    With ``keep_probe_digests=False`` the probe-reported digests are recomputed too, which
    models a genuine emulator defect: the guest itself saw the wrong byte. With ``True``
    only the transported dump changes, which models corruption between guest and host.
    """
    out = copy.deepcopy(capture)
    pid = out["probe"]["probe_id"]
    if pid in SOUND_PROBE_SPECS:
        spec = SOUND_PROBE_SPECS[pid]
        bspec = next(b for b in spec.buffers if b.name == case_name)
        buf = bytearray(dump_bytes(out, case_name))
        g = bspec.guard_bytes
        if region == "head_guard":
            offsets = list(range(0, g))
        elif region in ("pcm", "post_pcm"):
            offsets = list(range(g, g + bspec.pcm_bytes))
        elif region == "tail_guard":
            offsets = list(range(g + bspec.pcm_bytes, len(buf)))
        else:
            raise ValueError(f"unknown sound buffer region: {region}")
        target = offsets[index % len(offsets)]
        buf[target] ^= 0x01
        out["dumps"][case_name] = _sound_buf_to_dump(bspec, bytes(buf))
        if not keep_probe_digests:
            _write_sound_buffer_fields(out["probe"], spec, bspec, bytes(buf))
        return out
    if pid in FILEMGR_PROBE_SPECS:
        return filemgr_compat.mutate_filemgr_capture_byte(
            out,
            case_name,
            region,
            index,
            keep_probe_digests=keep_probe_digests,
            dump_bytes_fn=dump_bytes,
        )
    if pid in GL_PROBE_SPECS:
        return gl_compat.mutate_gl_capture_byte(
            out,
            GL_PROBE_SPECS[pid],
            case_name,
            region,
            index,
            dump_bytes_fn=dump_bytes,
            keep_probe_digests=keep_probe_digests,
        )
    if pid in EVENTMGR_PROBE_SPECS:
        return eventmgr_compat.mutate_capture_byte(
            out,
            case_name,
            region,
            index,
            keep_probe_digests=keep_probe_digests,
            dump_bytes_fn=dump_bytes,
        )
    spec = PROBE_SPECS[pid]
    case = next(c for c in spec.cases if c.name == case_name)
    buf = bytearray(dump_bytes(out, case_name))
    image = case.height * case.row_bytes
    top, left, bottom, right = case.roi
    offsets: list[int] = []
    for o in range(len(buf)):
        y, col = divmod(o, case.row_bytes)
        if o >= image:
            kind = "tail_guard"
        elif col >= case.width * 4:
            kind = "padding"
        elif top <= y < bottom and left <= col // 4 < right:
            kind = "roi"
        else:
            kind = "border_guard"
        if kind == region:
            offsets.append(o)
    if not offsets:
        raise ValueError(f"case {case_name} has no {region} bytes")
    target = offsets[index % len(offsets)]
    buf[target] ^= 0x01
    out["dumps"][case_name] = _buf_to_dump(case, bytes(buf))
    if not keep_probe_digests:
        _write_case_fields(out["probe"], spec, case, bytes(buf))
    return out


# ----------------------------------------------------------------- per-capture checks


@dataclass
class Finding:
    kind: str
    profile: str
    field: str
    detail: str
    advisory: bool = False

    def line(self) -> str:
        prefix = f"ADVISORY {self.kind}" if self.advisory else self.kind
        return f"{prefix} profile={self.profile} field={self.field} {self.detail}".rstrip()


def check_capture(capture: dict[str, Any], *, store_profile: str | None = None) -> list[Finding]:
    """Integrity checks a single capture must pass before it may be compared."""
    probe = capture.get("probe", {})
    profile = store_profile or capture.get("profile", "?")
    out: list[Finding] = []

    def bad(kind: str, fld: str, detail: str, *, advisory: bool = False) -> None:
        out.append(Finding(kind, profile, fld, detail, advisory=advisory))

    if capture.get("schema") != CAPTURE_SCHEMA:
        bad("SCHEMA_MISMATCH", "schema", f"capture schema={capture.get('schema')!r}")
    if probe.get("schema") != PROBE_SCHEMA:
        bad("SCHEMA_MISMATCH", "probe.schema", f"probe schema={probe.get('schema')!r}")
    if probe.get("probe_status") != "complete":
        bad("INCOMPLETE_CAPTURE", "probe_status", f"value={probe.get('probe_status')!r}")
    for key in REQUIRED_PROVENANCE:
        value = probe.get(key)
        if value is None or value == "":
            bad("MISSING_PROVENANCE", key, "required provenance field absent")
    pid = probe.get("probe_id", "")
    qd_spec = PROBE_SPECS.get(pid)
    snd_spec = SOUND_PROBE_SPECS.get(pid)
    fm_spec = FILEMGR_PROBE_SPECS.get(pid)
    gl_spec = GL_PROBE_SPECS.get(pid)
    evt_spec = EVENTMGR_PROBE_SPECS.get(pid)
    if qd_spec is None and snd_spec is None and fm_spec is None and gl_spec is None and evt_spec is None:
        bad("UNKNOWN_PROBE", "probe_id", f"value={pid!r}")
        return out
    expected_seed = (
        qd_spec.input_seed
        if qd_spec is not None
        else (
            snd_spec.input_seed
            if snd_spec is not None
            else (
                fm_spec.input_seed
                if fm_spec is not None
                else (gl_spec.input_seed if gl_spec is not None else evt_spec.input_seed)
            )
        )
    )
    if probe.get("input_seed") != f"0x{expected_seed:08x}":
        bad("LAYOUT_MISMATCH", "input_seed", f"value={probe.get('input_seed')!r}")

    route = probe.get("active_route")
    if store_profile is not None and route != store_profile:
        bad("STORE_ROUTE_MISMATCH", "active_route", f"capture route={route!r} filed under {store_profile}")
    declared = probe.get("declared_route", "none")
    if declared not in ("none", route):
        bad("ROUTE_MISMATCH", "declared_route", f"harness declared {declared!r}, probe observed {route!r}")
    host_fork = capture.get("host", {}).get("probe_data_fork_sha256")
    if host_fork is not None and host_fork != probe.get("probe_sha256"):
        bad(
            "PROBE_IDENTITY_MISMATCH",
            "probe_sha256",
            f"guest hashed {probe.get('probe_sha256')} but host staged {host_fork}",
        )

    if snd_spec is not None:
        _check_sound_capture(capture, snd_spec, profile=profile, bad=bad)
        return out
    if fm_spec is not None:
        filemgr_compat.check_filemgr_capture(
            capture,
            fm_spec,
            profile=profile,
            hardware_profile=HARDWARE,
            bad=bad,
            dump_bytes_fn=dump_bytes,
            first_difference_fn=first_difference,
            capture_error_cls=CaptureError,
        )
        return out
    if gl_spec is not None:
        gl_compat.check_gl_capture(
            capture,
            gl_spec,
            profile=profile,
            hardware_profile=HARDWARE,
            accelerated_profile=ACCELERATED,
            dump_bytes_fn=dump_bytes,
            bad=bad,
        )
        return out
    if evt_spec is not None:
        eventmgr_compat.check_eventmgr_capture(
            capture,
            evt_spec,
            profile=profile,
            hardware_profile=HARDWARE,
            bad=bad,
            dump_bytes_fn=dump_bytes,
            first_difference_fn=first_difference,
            capture_error_cls=CaptureError,
        )
        return out
    assert qd_spec is not None
    spec = qd_spec

    for case in spec.cases:
        p = f"case.{case.name}."
        for key in REQUIRED_CASE_FIELDS:
            if p + key not in probe:
                bad("MISSING_PROVENANCE", p + key, "required case field absent")
        layout = {
            "width": str(case.width),
            "height": str(case.height),
            "row_bytes": str(case.row_bytes),
            "clip": ",".join(map(str, case.clip)),
            "dst_rect": ",".join(map(str, case.dst)),
            "src_rect": ",".join(map(str, case.src_rect)),
            "roi": ",".join(map(str, case.roi)),
        }
        for key, want in layout.items():
            if probe.get(p + key) != want:
                bad("LAYOUT_MISMATCH", p + key, f"value={probe.get(p + key)!r} pinned={want!r}")
        try:
            buf = dump_bytes(capture, case.name)
            recomputed = region_digests(spec, case, buf)
        except CaptureError as exc:
            bad("DUMP_INVALID", f"dump.{case.name}", str(exc))
            continue
        for key, digest in recomputed.items():
            if probe.get(p + key) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    p + key,
                    f"probe reported {probe.get(p + key)} but dump hashes to {digest}",
                )
        model = model_buffer(spec, case)
        if buf != model:
            off = first_difference(buf, model)
            assert off is not None
            y, col = divmod(off, case.row_bytes)
            # Real PPC hardware is the reference, not our analytic model: surface any
            # hardware disagreement as advisory so the capture is preserved for review,
            # while emulator observations still hard-fail on MODEL_MISMATCH.
            bad(
                "MODEL_MISMATCH",
                f"dump.{case.name}",
                f"first differing byte offset={off} row={y} col_byte={col} "
                f"observed=0x{buf[off]:02x} model=0x{model[off]:02x}",
                advisory=(profile == HARDWARE),
            )
    return out


def _check_sound_capture(
    capture: dict[str, Any],
    spec: SoundProbeSpec,
    *,
    profile: str,
    bad: Any,
) -> None:
    probe = capture.get("probe", {})
    hw_advisory = profile == HARDWARE
    for key in REQUIRED_SOUND_FIELDS:
        if probe.get(key) in (None, ""):
            bad("MISSING_PROVENANCE", key, "required sound probe field absent")

    by_name = {b.name: b for b in spec.buffers}
    pinned_layout = {
        "case_count": "3",
        "case.seq_playback.pcm16_format": by_name["pcm16_stereo"].format_str,
        "case.seq_playback.pcm8_format": by_name["pcm8_mono"].format_str,
        "case.flush_quiet.pcm_format": by_name["pcm8_flush"].format_str,
    }
    for key, want in pinned_layout.items():
        if key in probe and probe.get(key) != want:
            bad("LAYOUT_MISMATCH", key, f"value={probe.get(key)!r} pinned={want!r}")

    for bspec in spec.buffers:
        p = f"case.{bspec.name}."
        for key in REQUIRED_SOUND_BUFFER_FIELDS:
            if probe.get(p + key) in (None, ""):
                bad("MISSING_PROVENANCE", p + key, "required sound buffer field absent")
        for key, want in (("pcm_bytes", str(bspec.pcm_bytes)), ("guard_bytes", str(bspec.guard_bytes))):
            if p + key in probe and probe.get(p + key) != want:
                bad("LAYOUT_MISMATCH", p + key, f"value={probe.get(p + key)!r} pinned={want!r}")
        try:
            buf = dump_bytes(capture, bspec.name)
            recomputed = sound_region_digests(bspec, buf)
        except CaptureError as exc:
            bad("DUMP_INVALID", f"dump.{bspec.name}", str(exc))
            continue
        for key, digest in recomputed.items():
            if probe.get(p + key) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    p + key,
                    f"probe reported {probe.get(p + key)} but dump hashes to {digest}",
                )
        model = sound_model_buffer(spec, bspec)
        if buf != model:
            off = first_difference(buf, model)
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                f"dump.{bspec.name}",
                f"first differing byte offset={off} observed=0x{buf[off]:02x} model=0x{model[off]:02x}",
                advisory=hw_advisory,
            )
        if probe.get(p + "pre_pcm_sha256") != probe.get(p + "post_pcm_sha256"):
            bad(
                "MODEL_MISMATCH",
                p + "post_pcm_sha256",
                f"pre={probe.get(p + 'pre_pcm_sha256')} post={probe.get(p + 'post_pcm_sha256')}",
                advisory=hw_advisory,
            )

    expected_exact = {
        "case.seq_playback.new_channel_err": "0",
        "case.seq_playback.cmd_cb1_err": "0",
        "case.seq_playback.cmd_buf16_err": "0",
        "case.seq_playback.cmd_cb2_err": "0",
        "case.seq_playback.cmd_buf8_err": "0",
        "case.seq_playback.cmd_cb3_err": "0",
        "case.seq_playback.cmd_cb4_err": "0",
        "case.seq_playback.timed_out": "0",
        "case.seq_playback.status_err": "0",
        "case.seq_playback.status_busy": "0",
        "case.seq_playback.status_paused": "0",
        "case.seq_playback.dispose_err": "0",
        "case.seq_playback.callback_count": str(spec.seq_expected_count),
        "case.seq_playback.callback_order": spec.seq_expected_callbacks,
        "case.flush_quiet.new_channel_err": "0",
        "case.flush_quiet.cmd_buf_err": "0",
        "case.flush_quiet.cmd_flushed_cb_err": "0",
        "case.flush_quiet.cmd_flush_err": "0",
        "case.flush_quiet.cmd_quiet_err": "0",
        "case.flush_quiet.cmd_post_cb_err": "0",
        "case.flush_quiet.timed_out": "0",
        "case.flush_quiet.status_err": "0",
        "case.flush_quiet.status_busy": "0",
        "case.flush_quiet.dispose_err": "0",
        "case.flush_quiet.callback_count": str(spec.flush_expected_count),
        "case.flush_quiet.callback_order": spec.flush_expected_callbacks,
        "case.invalid_calls.bad_synth_chan_null": "1",
        "case.invalid_calls.valid_chan_open_err": "0",
        "case.invalid_calls.valid_chan_dispose_err": "0",
    }
    for key, want in expected_exact.items():
        obs = probe.get(key)
        if obs is not None and obs != want:
            bad("MODEL_MISMATCH", key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)

    for key in (
        "case.invalid_calls.bad_synth_err",
        "case.invalid_calls.unknown_info_err",
        "case.invalid_calls.null_chan_cmd_err",
        "case.invalid_calls.null_chan_dispose_err",
    ):
        obs = probe.get(key)
        if obs == "0":
            bad("MODEL_MISMATCH", key, "expected nonzero OSErr for invalid Sound Manager call", advisory=hw_advisory)


# ------------------------------------------------------- normalization / catalogue


def _is_protected(name: str) -> bool:
    return any(fnmatch.fnmatchcase(name, pat) for pat in PROTECTED_PATTERNS)


def load_allowlist(path: Path) -> list[dict[str, str]]:
    doc = json.loads(Path(path).read_text())
    if doc.get("schema") != NORMALIZATION_SCHEMA:
        raise CaptureError(f"{path}: schema must be {NORMALIZATION_SCHEMA}")
    entries = doc.get("allowlist")
    if not isinstance(entries, list):
        raise CaptureError(f"{path}: allowlist must be a list")
    validate_allowlist(entries)
    return entries


def validate_allowlist(entries: Iterable[dict[str, str]]) -> None:
    for entry in entries:
        pattern = entry.get("field", "")
        if not pattern or not entry.get("class") or not entry.get("reason"):
            raise CaptureError(f"allowlist entry needs field, class and reason: {entry!r}")
        if entry["class"] not in ("timestamp", "heap_pointer", "lease_or_boot_id"):
            raise CaptureError(f"allowlist class {entry['class']!r} is not permitted")
        # A pattern is rejected if it is itself protected, is wildcard-only, or reaches
        # any protected field the probe actually emits; a glob broad enough to touch a
        # digest therefore never passes.
        reach = [n for n in _protected_corpus() if fnmatch.fnmatchcase(n, pattern)]
        if pattern.strip("*.?") == "" or _is_protected(pattern) or reach:
            raise CaptureError(
                f"allowlist may not normalize protected field pattern {pattern!r} (reaches {reach[:3]})"
            )


@functools.lru_cache(maxsize=None)
def _protected_corpus() -> tuple[str, ...]:
    names: set[str] = set(REQUIRED_PROVENANCE)
    for pid in ALL_PROBE_IDS:
        cap = synthesize_capture(FALLBACK, pid)
        names |= set(cap["probe"])
        for case, slot in cap["dumps"].items():
            names |= {f"dump.{case}.r{i:02d}" for i in range(len(slot["rows"]))}
            names.add(f"dump.{case}.tail")
    return tuple(sorted(n for n in names if _is_protected(n)))


def normalize(probe: dict[str, str], allowlist: Iterable[dict[str, str]]) -> dict[str, str]:
    pats = [e["field"] for e in allowlist]
    return {
        k: ("<normalized>" if any(fnmatch.fnmatchcase(k, p) for p in pats) else v)
        for k, v in probe.items()
    }


def load_catalogue(path: Path) -> list[dict[str, Any]]:
    doc = json.loads(Path(path).read_text())
    if doc.get("schema") != CATALOGUE_SCHEMA:
        raise CaptureError(f"{path}: schema must be {CATALOGUE_SCHEMA}")
    entries = doc.get("entries")
    if not isinstance(entries, list):
        raise CaptureError(f"{path}: entries must be a list")
    validate_catalogue(entries)
    return entries


def validate_catalogue(entries: list[dict[str, Any]]) -> None:
    seen: set[tuple[str, str, str, str]] = set()
    for entry in entries:
        missing = [k for k in CATALOGUE_REQUIRED if k not in entry or entry[k] in (None, "")]
        if missing:
            raise CaptureError(f"catalogue entry missing {missing}: {entry!r}")
        if entry["status"] not in CATALOGUE_STATUSES:
            raise CaptureError(f"catalogue status {entry['status']!r} not in {sorted(CATALOGUE_STATUSES)}")
        if entry["profile"] not in PROFILES or entry["baseline"] not in PROFILES:
            raise CaptureError(f"catalogue profile/baseline must be one of {PROFILES}: {entry!r}")
        if entry["profile"] == entry["baseline"]:
            raise CaptureError(f"catalogue entry compares a profile with itself: {entry!r}")
        if entry["field"] in AXIS_FIELDS or entry["field"] in RENDERER_IDENTITY_FIELDS:
            raise CaptureError(f"catalogue may not except axis or renderer identity field {entry['field']!r}")
        key = (entry["probe_id"], entry["profile"], entry["baseline"], entry["field"])
        if key in seen:
            raise CaptureError(f"duplicate catalogue key {key}")
        seen.add(key)


# ------------------------------------------------------------------- comparison


@dataclass
class Comparison:
    baseline: str
    profile: str
    probe_id: str
    status: str  # MEASURED or UNMEASURED
    fields: list[tuple[str, str, str, str]] = dc_field(default_factory=list)  # verdict, field, base, obs
    stale: list[str] = dc_field(default_factory=list)
    detail: str = ""

    def counts(self) -> dict[str, int]:
        out = {MATCH: 0, EXPLAINED_DIFF: 0, OPEN_DIFF: 0, UNEXPLAINED_DIFF: 0}
        for verdict, *_ in self.fields:
            out[verdict] += 1
        out[STALE_EXCEPTION] = len(self.stale)
        return out

    @property
    def failing(self) -> bool:
        c = self.counts()
        return any(c[v] for v in FAILING_VERDICTS)

    def verdict(self) -> str:
        if self.status == UNMEASURED:
            return UNMEASURED
        return "FAIL" if self.failing else "PASS"


_ABSENT = "<absent>"


def compare_captures(
    baseline: dict[str, Any],
    observed: dict[str, Any],
    *,
    baseline_profile: str,
    profile: str,
    catalogue: list[dict[str, Any]],
    allowlist: list[dict[str, str]],
) -> Comparison:
    probe_id = observed["probe"].get("probe_id", "?")
    cmp_ = Comparison(baseline_profile, profile, probe_id, "MEASURED")
    b = normalize(baseline["probe"], allowlist)
    o = normalize(observed["probe"], allowlist)
    entries = {
        e["field"]: e
        for e in catalogue
        if e["probe_id"] == probe_id and e["profile"] == profile and e["baseline"] == baseline_profile
    }
    # Renderer identity fields (GL_VENDOR/RENDERER/VERSION/EXTENSIONS) are separated
    # from cross-profile portable comparisons, while still compared within one profile
    # during repeatability checks (baseline_profile == profile).
    excluded = AXIS_FIELDS | (RENDERER_IDENTITY_FIELDS if baseline_profile != profile else frozenset())
    keys = sorted((set(b) | set(o)) - excluded)
    for key in keys:
        bv, ov = b.get(key, _ABSENT), o.get(key, _ABSENT)
        entry = entries.get(key)
        if bv == ov:
            cmp_.fields.append((MATCH, key, bv, ov))
            if entry is not None:
                cmp_.stale.append(f"{key}: recorded {entry['expected']!r}->{entry['observed']!r} no longer differs")
            continue
        if entry is not None and entry["expected"] == bv and entry["observed"] == ov:
            verdict = EXPLAINED_DIFF if entry["status"] == "accepted" else OPEN_DIFF
            cmp_.fields.append((verdict, key, bv, ov))
            continue
        cmp_.fields.append((UNEXPLAINED_DIFF, key, bv, ov))
        if entry is not None:
            cmp_.stale.append(
                f"{key}: recorded {entry['expected']!r}->{entry['observed']!r} but now {bv!r}->{ov!r}"
            )
    for key, entry in entries.items():
        if key not in keys:
            cmp_.stale.append(f"{key}: field absent from both captures")
    return cmp_


def _diff_locations(baseline: dict[str, Any], observed: dict[str, Any], key: str) -> str:
    """For a differing case digest, name the first differing dump byte (diagnosis aid)."""
    parts = key.split(".")
    if len(parts) != 3 or parts[0] != "case":
        return ""
    try:
        a, b = dump_bytes(baseline, parts[1]), dump_bytes(observed, parts[1])
    except CaptureError:
        return ""
    off = first_difference(a, b)
    return "" if off is None else f" first_dump_diff_offset={off}"


# ----------------------------------------------------------------------- stores


@dataclass
class StoreView:
    root: Path
    captures: dict[str, dict[str, dict[str, Any]]]  # profile -> probe_id -> capture
    errors: list[Finding]
    hardware_marker: bool
    advisories: list[Finding] = dc_field(default_factory=list)


def load_capture_file(path: Path) -> dict[str, Any]:
    try:
        doc = json.loads(Path(path).read_text())
    except json.JSONDecodeError as exc:
        raise CaptureError(f"{path}: {exc}") from exc
    if not isinstance(doc, dict) or "probe" not in doc or "dumps" not in doc:
        raise CaptureError(f"{path}: not an api-compat capture")
    return doc


def load_store(root: Path) -> StoreView:
    root = Path(root)
    captures: dict[str, dict[str, dict[str, Any]]] = {p: {} for p in PROFILES}
    errors: list[Finding] = []
    advisories: list[Finding] = []
    marker = (root / STORE_DIRS[HARDWARE] / "UNMEASURED").is_file()
    for profile, rel in STORE_DIRS.items():
        d = root / rel
        if not d.is_dir():
            errors.append(Finding("STORE_MISSING", profile, str(rel), "store directory absent"))
            continue
        for path in sorted(d.glob("*.json")):
            try:
                cap = load_capture_file(path)
            except CaptureError as exc:
                errors.append(Finding("CAPTURE_INVALID", profile, path.name, str(exc)))
                continue
            if profile == HARDWARE:
                errors.extend(_check_reference(cap, path))
            elif cap.get("attestation"):
                errors.append(
                    Finding("STORE_CONTAMINATED", profile, path.name, "observation carries a hardware attestation")
                )
            for finding in check_capture(cap, store_profile=profile):
                (advisories if finding.advisory else errors).append(finding)
            pid = cap["probe"].get("probe_id", path.stem)
            if path.stem != pid:
                errors.append(Finding("CAPTURE_INVALID", profile, path.name, f"file name must be {pid}.json"))
            captures[profile][pid] = cap
    if marker and captures[HARDWARE]:
        errors.append(
            Finding(
                "STORE_CONTAMINATED",
                HARDWARE,
                "UNMEASURED",
                "marker present beside a capture; remove the marker when an attested capture lands",
            )
        )
    return StoreView(root, captures, errors, marker, advisories)


def _check_reference(cap: dict[str, Any], path: Path) -> list[Finding]:
    out = []
    host = cap.get("host", {}) or {}
    leaked = sorted(EMULATOR_HOST_KEYS & set(host))
    if leaked:
        out.append(
            Finding("STORE_CONTAMINATED", HARDWARE, path.name, f"emulator provenance {leaked} in hardware store")
        )
    att = cap.get("attestation") or {}
    missing = [k for k in ATTESTATION_REQUIRED if not att.get(k)]
    if missing:
        out.append(Finding("STORE_CONTAMINATED", HARDWARE, path.name, f"attestation missing {missing}"))
    return out


# ----------------------------------------------------------------------- report


@dataclass
class Report:
    probe_id: str
    lines: list[str]
    failing: bool
    hardware_measured: bool
    guest_to_guest: str
    complete: bool = False


def build_report(
    root: Path,
    probe_id: str = QD_PROBE_ID,
    *,
    catalogue_path: Path | None = None,
    allowlist_path: Path | None = None,
) -> Report:
    root = Path(root)
    lines: list[str] = [f"API-COMPAT probe_id={probe_id} root={root}"]
    if probe_id not in ALL_PROBE_IDS:
        lines.append(f"UNKNOWN_PROBE probe_id={probe_id!r} known={list(ALL_PROBE_IDS)}")
        lines.append("VERDICT=FAIL")
        return Report(probe_id, lines, True, False, "FAIL", False)
    failing = False
    try:
        allowlist = load_allowlist(allowlist_path or root / "normalization.json")
        catalogue = load_catalogue(catalogue_path or root / "catalogue.json")
    except (CaptureError, OSError, json.JSONDecodeError) as exc:
        lines.append(f"CONFIG_INVALID {exc}")
        lines.append("VERDICT=FAIL")
        return Report(probe_id, lines, True, False, "FAIL", False)
    store = load_store(root)
    for err in store.errors:
        lines.append(err.line())
        failing = True
    for adv in store.advisories:
        lines.append(adv.line())

    caps = {p: store.captures[p].get(probe_id) for p in PROFILES}
    hw = caps[HARDWARE]
    hardware_measured = hw is not None and not any(e.profile == HARDWARE for e in store.errors)
    if hw is None:
        lines.append(f"hardware_ppc_922={UNMEASURED} (no attested capture in {STORE_DIRS[HARDWARE]})")
    for p in (FALLBACK, ACCELERATED):
        if caps[p] is None:
            lines.append(f"{p}={UNMEASURED} (no capture in {STORE_DIRS[p]})")

    comparisons: list[Comparison] = []
    pairs = [(HARDWARE, FALLBACK), (HARDWARE, ACCELERATED), (FALLBACK, ACCELERATED)]
    for base_p, obs_p in pairs:
        if caps[base_p] is None or caps[obs_p] is None:
            missing = base_p if caps[base_p] is None else obs_p
            comparisons.append(
                Comparison(base_p, obs_p, probe_id, UNMEASURED, detail=f"{missing} capture absent")
            )
            continue
        comparisons.append(
            compare_captures(
                caps[base_p],
                caps[obs_p],
                baseline_profile=base_p,
                profile=obs_p,
                catalogue=catalogue,
                allowlist=allowlist,
            )
        )
    for c in comparisons:
        if c.status == UNMEASURED:
            lines.append(f"COMPARE baseline={c.baseline} profile={c.profile} verdict={UNMEASURED} ({c.detail})")
            continue
        n = c.counts()
        lines.append(
            f"COMPARE baseline={c.baseline} profile={c.profile} fields={len(c.fields)} "
            f"match={n[MATCH]} explained={n[EXPLAINED_DIFF]} open={n[OPEN_DIFF]} "
            f"unexplained={n[UNEXPLAINED_DIFF]} stale={n[STALE_EXCEPTION]} verdict={c.verdict()}"
        )
        for verdict, key, bv, ov in c.fields:
            if verdict != MATCH:
                where = _diff_locations(caps[c.baseline], caps[c.profile], key)
                lines.append(f"  {verdict} ({probe_id}, {c.profile}, {key}) baseline={bv} observed={ov}{where}")
        for s in c.stale:
            lines.append(f"  {STALE_EXCEPTION} ({probe_id}, {c.profile}) {s}")
        failing = failing or c.failing
    g2g = next(c for c in comparisons if c.baseline == FALLBACK)
    # All three pairwise comparisons must be measured before overall can report PASS;
    # a present hardware capture with a missing guest observation stays INCOMPLETE.
    complete = hardware_measured and all(c.status == "MEASURED" for c in comparisons)
    overall = "FAIL" if failing else ("PASS" if complete else "INCOMPLETE")
    lines.append(
        f"VERDICT guest_to_guest={g2g.verdict()} "
        f"hardware_ppc_922={'MEASURED' if hardware_measured else UNMEASURED} "
        f"overall={overall}"
    )
    return Report(probe_id, lines, failing, hardware_measured, g2g.verdict(), complete)


# ----------------------------------------------------------------------- ingest


def macbinary_data_fork(blob: bytes) -> bytes:
    if len(blob) < 128 or blob[0] != 0 or blob[74] != 0:
        raise CaptureError("not a MacBinary file")
    length = int.from_bytes(blob[83:87], "big")
    if 128 + length > len(blob):
        raise CaptureError("MacBinary data fork length exceeds file")
    return blob[128 : 128 + length]


def ingest(
    probe_text: str,
    *,
    profile: str,
    root: Path,
    host: dict[str, Any] | None = None,
    attestation: dict[str, Any] | None = None,
    probe_bin: Path | None = None,
    write: bool = True,
) -> tuple[dict[str, Any], list[Finding]]:
    if profile not in PROFILES:
        raise CaptureError(f"profile must be one of {PROFILES}")
    parsed = parse_probe_text(probe_text)
    host = dict(host or {})
    if probe_bin is not None:
        blob = Path(probe_bin).read_bytes()
        host["probe_bin_sha256"] = hashlib.sha256(blob).hexdigest()
        host["probe_data_fork_sha256"] = hashlib.sha256(macbinary_data_fork(blob)).hexdigest()
    capture: dict[str, Any] = {
        "schema": CAPTURE_SCHEMA,
        "profile": profile,
        "probe": parsed["probe"],
        "dumps": parsed["dumps"],
        "host": host,
    }
    if profile == HARDWARE:
        capture["attestation"] = attestation or {}
        findings = _check_reference(capture, Path(f"{profile}.json"))
    elif attestation:
        raise CaptureError("attestations belong to hardware-ppc-922 captures only")
    else:
        findings = []
    findings += check_capture(capture, store_profile=profile)
    blocking = [f for f in findings if not f.advisory]
    if write and not blocking:
        dest = Path(root) / STORE_DIRS[profile] / f"{capture['probe']['probe_id']}.json"
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(json.dumps(capture, indent=1, sort_keys=True) + "\n")
    return capture, findings


RAW_RUN_SCHEMA = "api-compat-raw-run-v1"
RAW_PROBE_FILENAME = "api_compat_probe.txt"
RAW_META_FILENAME = "metadata.json"


def stage_raw_run(
    probe_text: str,
    *,
    run_dir: Path,
    profile: str,
    host: dict[str, Any] | None = None,
    attestation: dict[str, Any] | None = None,
    probe_bin: Path | None = None,
) -> Path:
    """Write one raw repeat and its metadata into an isolated run directory before ingest."""
    if profile not in PROFILES:
        raise CaptureError(f"profile must be one of {PROFILES}")
    if profile != HARDWARE and attestation:
        raise CaptureError("attestations belong to hardware-ppc-922 captures only")
    run_dir = Path(run_dir)
    if run_dir.exists() and any(run_dir.iterdir()):
        raise CaptureError(f"run directory {run_dir} already contains files; use a separate directory per repeat")
    # Parse up front so malformed raw text is caught before staging.
    parse_probe_text(probe_text)
    host_meta = dict(host or {})
    if probe_bin is not None:
        blob = Path(probe_bin).read_bytes()
        host_meta["probe_bin_sha256"] = hashlib.sha256(blob).hexdigest()
        host_meta["probe_data_fork_sha256"] = hashlib.sha256(macbinary_data_fork(blob)).hexdigest()
    meta: dict[str, Any] = {
        "schema": RAW_RUN_SCHEMA,
        "profile": profile,
        "host": host_meta,
    }
    if attestation is not None:
        meta["attestation"] = dict(attestation)
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / RAW_PROBE_FILENAME).write_text(probe_text)
    (run_dir / RAW_META_FILENAME).write_text(json.dumps(meta, indent=2, sort_keys=True) + "\n")
    return run_dir


def check_repeatability(
    run_dirs: Iterable[Path],
    *,
    profile: str,
    allowlist: list[dict[str, str]],
) -> tuple[bool, list[str], dict[str, Any] | None]:
    """Verify >=2 separate raw repeat directories agree on every non-allowlisted field."""
    if profile not in PROFILES:
        raise CaptureError(f"profile must be one of {PROFILES}")
    dirs = [Path(d) for d in run_dirs]
    if len(dirs) < 2:
        raise CaptureError("repeatability check requires at least 2 separate run directories")
    resolved = [d.resolve() for d in dirs]
    if len(set(resolved)) != len(resolved):
        raise CaptureError("repeatability check requires distinct run directories")

    lines: list[str] = [f"API-COMPAT-REPEATS profile={profile} runs={len(dirs)}"]
    captures: list[dict[str, Any]] = []
    failing = False
    for idx, d in enumerate(dirs):
        probe_path = d / RAW_PROBE_FILENAME
        meta_path = d / RAW_META_FILENAME
        if not probe_path.is_file():
            lines.append(f"REPEAT_INVALID run={idx} dir={d.name} missing {RAW_PROBE_FILENAME}")
            failing = True
            continue
        meta: dict[str, Any] = {}
        if meta_path.is_file():
            meta = json.loads(meta_path.read_text())
            if meta.get("schema") != RAW_RUN_SCHEMA:
                lines.append(f"REPEAT_INVALID run={idx} dir={d.name} bad metadata schema={meta.get('schema')!r}")
                failing = True
                continue
            if meta.get("profile") != profile:
                lines.append(
                    f"REPEAT_INVALID run={idx} dir={d.name} metadata profile={meta.get('profile')!r} != {profile!r}"
                )
                failing = True
                continue
        cap, findings = ingest(
            probe_path.read_text(errors="replace"),
            profile=profile,
            root=d,
            host=meta.get("host"),
            attestation=meta.get("attestation"),
            write=False,
        )
        for f in findings:
            lines.append(f"run={idx} {f.line()}")
            if not f.advisory:
                failing = True
        captures.append(cap)

    if failing or len(captures) != len(dirs):
        lines.append(f"REPEAT_FAILED profile={profile} runs={len(dirs)}")
        return False, lines, None

    base = captures[0]
    for idx, other in enumerate(captures[1:], start=1):
        cmp_ = compare_captures(
            base,
            other,
            baseline_profile=profile,
            profile=profile,
            catalogue=[],
            allowlist=allowlist,
        )
        if cmp_.failing:
            failing = True
            for verdict, key, bv, ov in cmp_.fields:
                if verdict != MATCH:
                    where = _diff_locations(base, other, key)
                    lines.append(f"REPEAT_DRIFT run={idx} field={key} run0={bv} run{idx}={ov}{where}")
    if failing:
        lines.append(f"REPEAT_FAILED profile={profile} runs={len(dirs)}")
        return False, lines, None
    lines.append(f"REPEATABLE profile={profile} runs={len(dirs)} probe_id={base['probe'].get('probe_id', '?')}")
    return True, lines, base


# -------------------------------------------------------------------------- CLI


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    rep = sub.add_parser("report", help="compare every store and print verdicts")
    rep.add_argument("--root", type=Path, default=DEFAULT_ROOT)
    rep.add_argument("--probe-id", default="qd-srccopy-clipped-padded-v1")
    rep.add_argument("--catalogue", type=Path)
    rep.add_argument("--allowlist", type=Path)
    rep.add_argument(
        "--require-hardware",
        action="store_true",
        help="exit 2 when the hardware reference or any pairwise comparison is UNMEASURED",
    )
    ing = sub.add_parser("ingest", help="validate a probe output and file it in its store")
    ing.add_argument("--root", type=Path, default=DEFAULT_ROOT)
    ing.add_argument("--profile", required=True, choices=PROFILES)
    ing.add_argument("--probe-output", type=Path, required=True)
    ing.add_argument("--host-json", type=Path)
    ing.add_argument("--attestation", type=Path)
    ing.add_argument("--probe-bin", type=Path)
    stg = sub.add_parser(
        "stage-run",
        help="preserve one raw repeat and its metadata in its own directory before ingestion",
    )
    stg.add_argument("--run-dir", type=Path, required=True)
    stg.add_argument("--profile", required=True, choices=PROFILES)
    stg.add_argument("--probe-output", type=Path, required=True)
    stg.add_argument("--host-json", type=Path)
    stg.add_argument("--attestation", type=Path)
    stg.add_argument("--probe-bin", type=Path)
    chk = sub.add_parser(
        "check-repeats",
        help="verify repeatability across >=2 staged raw run directories before selecting a reference",
    )
    chk.add_argument("--profile", required=True, choices=PROFILES)
    chk.add_argument("--allowlist", type=Path, default=DEFAULT_ROOT / "normalization.json")
    chk.add_argument("run_dirs", type=Path, nargs="+")
    args = ap.parse_args(argv)

    if args.cmd == "report":
        report = build_report(
            args.root, args.probe_id, catalogue_path=args.catalogue, allowlist_path=args.allowlist
        )
        print("\n".join(report.lines))
        if report.failing:
            return 1
        if args.require_hardware and not report.complete:
            return 2
        return 0

    if args.cmd == "stage-run":
        host = json.loads(args.host_json.read_text()) if args.host_json else None
        att = json.loads(args.attestation.read_text()) if args.attestation else None
        try:
            dest = stage_raw_run(
                args.probe_output.read_text(errors="replace"),
                run_dir=args.run_dir,
                profile=args.profile,
                host=host,
                attestation=att,
                probe_bin=args.probe_bin,
            )
        except CaptureError as exc:
            print(f"STAGE_REFUSED {exc}")
            return 1
        print(f"STAGED profile={args.profile} run_dir={dest}")
        return 0

    if args.cmd == "check-repeats":
        try:
            allowlist = load_allowlist(args.allowlist)
            ok, lines, _ = check_repeatability(args.run_dirs, profile=args.profile, allowlist=allowlist)
        except (CaptureError, OSError, json.JSONDecodeError) as exc:
            print(f"REPEAT_FAILED {exc}")
            return 1
        print("\n".join(lines))
        return 0 if ok else 1

    host = json.loads(args.host_json.read_text()) if args.host_json else None
    att = json.loads(args.attestation.read_text()) if args.attestation else None
    try:
        _, findings = ingest(
            args.probe_output.read_text(errors="replace"),
            profile=args.profile,
            root=args.root,
            host=host,
            attestation=att,
            probe_bin=args.probe_bin,
        )
    except CaptureError as exc:
        print(f"INGEST_REFUSED {exc}")
        return 1
    blocking = [f for f in findings if not f.advisory]
    advisories = [f for f in findings if f.advisory]
    for f in findings:
        print(f.line())
    if blocking:
        print("INGEST_REFUSED")
        return 1
    suffix = f" advisories={len(advisories)}" if advisories else ""
    print(f"INGESTED profile={args.profile}{suffix}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
