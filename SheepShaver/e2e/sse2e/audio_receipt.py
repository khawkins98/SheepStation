"""Layer-1 [AUDIO-OUT] log receipt and SDL disk-driver PCM capture helpers."""
from __future__ import annotations

import array
import hashlib
from pathlib import Path
import re
import subprocess
from typing import Any
import wave

DISK_DRIVER_MARK = "Using SDL/disk audio output"
AUDIO_FORMAT_RE = re.compile(
    r"^Audio: (?P<rate>\d+) Hz, (?P<bits>\d+)-bit, (?P<channels>\d+) ch"
)
BURST_RE = re.compile(
    r"^\[AUDIO-OUT\] burst=(?P<n>\d+) start_ms=(?P<start>\d+) end_ms=(?P<end>\d+) "
    r"src_frames=(?P<src>\d+) out_frames=(?P<out>\d+) peak=(?P<peak>\d+) "
    r"sources=(?P<sources>\S*) audible=(?P<audible>[01])"
)
EXIT_RE = re.compile(r"^\[AUDIO-OUT\] when=exit (?P<body>.*)$")


def parse_kv(text: str) -> dict[str, str]:
    """Parse space-separated ``key=value`` tokens from an ``[AUDIO-OUT]`` line."""
    return dict(part.split("=", 1) for part in text.split() if "=" in part)


def pcm_nonzero_frames(path: Path, channels: int, bits: int) -> int:
    """Count frames with any non-zero sample in an SDL disk-driver PCM file.

    Byte-order free on purpose: SDL3's disk driver writes the device format,
    which is little-endian on arm64 even though the emulator mixes S16BE
    (measured 2026-10-22, #2087), and a zero sample is zero in either order.
    16-bit only: 8-bit silence is 0x80, so a zero count would not mean silence.
    """
    if bits != 16:
        raise ValueError(f"unsupported capture format {bits}-bit")
    data = path.read_bytes()
    frame_bytes = 2 * channels
    data = data[: len(data) - len(data) % frame_bytes]
    if frame_bytes == 4:
        words = array.array("I")
    elif frame_bytes == 2:
        words = array.array("H")
    else:
        return sum(
            1
            for i in range(0, len(data), frame_bytes)
            if any(data[i : i + frame_bytes])
        )
    words.frombytes(data)
    return len(words) - words.count(0)


def wav_nonzero_frames(wav_path: Path) -> int | None:
    """Count non-zero PCM frames inside a decoded RIFF WAVE file."""
    if not wav_path.is_file():
        return None
    try:
        with wave.open(str(wav_path), "rb") as wf:
            nch = wf.getnchannels()
            sw = wf.getsampwidth()
            raw = wf.readframes(wf.getnframes())
    except (OSError, wave.Error, EOFError):
        return None
    frame_bytes = nch * sw
    if frame_bytes <= 0 or not raw:
        return 0
    return sum(
        1
        for i in range(0, len(raw) - (len(raw) % frame_bytes), frame_bytes)
        if any(raw[i : i + frame_bytes])
    )


def verify_encoded_audio(
    audio_path: Path,
    wav_path: Path,
    *,
    timeout: float = 60.0,
) -> dict[str, Any]:
    """Verify encoded audio decodability with macOS ``afinfo`` and ``afconvert``."""
    afinfo = subprocess.run(
        ["/usr/bin/afinfo", str(audio_path)],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    afconv = subprocess.run(
        ["/usr/bin/afconvert", "-f", "WAVE", "-d", "LEI16", str(audio_path), str(wav_path)],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    wav_sha = hashlib.sha256(wav_path.read_bytes()).hexdigest() if wav_path.is_file() else None
    wav_bytes = wav_path.stat().st_size if wav_path.is_file() else 0
    wav_nonzero = wav_nonzero_frames(wav_path)
    return {
        "afinfo_rc": afinfo.returncode,
        "afinfo_stdout": afinfo.stdout,
        "afinfo_stderr": afinfo.stderr,
        "afconvert_rc": afconv.returncode,
        "afconvert_stderr": afconv.stderr,
        "wav_bytes": wav_bytes,
        "wav_sha256": wav_sha,
        "wav_nonzero_frames": wav_nonzero,
    }


def score_playback_window(
    log_text: str,
    pcm_path: Path,
    start_line: int | None,
    end_line: int | None,
) -> dict[str, Any]:
    """Score playback between ``start_line`` and ``end_line`` using ``[AUDIO-OUT]`` + SDL PCM."""
    lines = log_text.splitlines()
    start = max(0, start_line or 0)
    end = len(lines) if end_line is None else min(len(lines), end_line)
    window_lines = lines[start:end]

    exit_matches = [m for ln in lines if (m := EXIT_RE.match(ln)) is not None]
    fmt_match = next(
        (m for ln in lines if (m := AUDIO_FORMAT_RE.match(ln)) is not None),
        None,
    )
    has_disk_driver = any(DISK_DRIVER_MARK in ln for ln in lines)
    if not exit_matches or fmt_match is None or not has_disk_driver or not pcm_path.is_file():
        return {
            "verdict": "UNMEASURED",
            "reason": "missing [AUDIO-OUT] exit receipt, audio format, SDL/disk driver, or PCM capture",
            "play_start_line": start,
            "play_end_line": end,
        }

    exit_kv = parse_kv(exit_matches[-1].group("body"))
    if exit_kv.get("device_open") != "1":
        return {
            "verdict": "UNMEASURED",
            "reason": f"audio device never opened: device_open={exit_kv.get('device_open')!r}",
            "play_start_line": start,
            "play_end_line": end,
        }

    channels = int(fmt_match.group("channels"))
    bits = int(fmt_match.group("bits"))
    pcm_nonzero = pcm_nonzero_frames(pcm_path, channels, bits)
    window_bursts = [
        m.groupdict()
        for ln in window_lines
        if (m := BURST_RE.match(ln)) is not None
    ]
    window_audible = sum(1 for b in window_bursts if b.get("audible") == "1")
    verdict = "PASS" if (window_audible > 0 and pcm_nonzero > 0) else "FAIL"
    return {
        "verdict": verdict,
        "play_start_line": start,
        "play_end_line": end,
        "window_bursts": len(window_bursts),
        "window_audible_bursts": window_audible,
        "pcm_nonzero_frames": pcm_nonzero,
        "pcm_bytes": pcm_path.stat().st_size,
        "exit": exit_kv,
    }
