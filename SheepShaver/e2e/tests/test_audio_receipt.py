"""Offline unit tests for ``sse2e.audio_receipt``."""
from __future__ import annotations

import hashlib
import struct
from types import SimpleNamespace
import wave

import pytest

from sse2e import audio_receipt


def test_regexes_and_parse_kv():
    fmt = audio_receipt.AUDIO_FORMAT_RE.match("Audio: 44100 Hz, 16-bit, 2 ch")
    assert fmt is not None
    assert fmt.groupdict() == {"rate": "44100", "bits": "16", "channels": "2"}

    burst = audio_receipt.BURST_RE.match(
        "[AUDIO-OUT] burst=1 start_ms=10 end_ms=20 src_frames=512 out_frames=512 "
        "peak=1234 sources=native, audible=1 rate=44100 ch=2 driver=sdl3"
    )
    assert burst is not None
    assert burst.groupdict()["sources"] == "native,"
    assert burst.groupdict()["audible"] == "1"

    exit_m = audio_receipt.EXIT_RE.match(
        "[AUDIO-OUT] when=exit frames=100 out_nonsilent=50 device_open=1"
    )
    assert exit_m is not None
    assert audio_receipt.parse_kv(exit_m["body"]) == {
        "frames": "100",
        "out_nonsilent": "50",
        "device_open": "1",
    }
    assert audio_receipt.DISK_DRIVER_MARK == "Using SDL/disk audio output"


def test_pcm_nonzero_frames_counts_stereo_mono_and_multi_channel(tmp_path):
    stereo = tmp_path / "stereo.pcm"
    # 3 stereo frames: silent, left-only non-zero, both non-zero, plus 1 stray byte.
    stereo.write_bytes(
        struct.pack("<6h", 0, 0, 123, 0, -5, 42) + b"\xff"
    )
    assert audio_receipt.pcm_nonzero_frames(stereo, channels=2, bits=16) == 2

    mono = tmp_path / "mono.pcm"
    mono.write_bytes(struct.pack("<4h", 0, 1, 0, -2))
    assert audio_receipt.pcm_nonzero_frames(mono, channels=1, bits=16) == 2

    quad = tmp_path / "quad.pcm"
    quad.write_bytes(struct.pack("<8h", 0, 0, 0, 0, 0, 0, 0, 7))
    assert audio_receipt.pcm_nonzero_frames(quad, channels=4, bits=16) == 1


def test_pcm_nonzero_frames_rejects_non_16bit(tmp_path):
    pcm = tmp_path / "eight.pcm"
    pcm.write_bytes(b"\x80\x80")
    with pytest.raises(ValueError, match="unsupported capture format 8-bit"):
        audio_receipt.pcm_nonzero_frames(pcm, channels=1, bits=8)


def test_wav_nonzero_frames_and_verify_encoded_audio(tmp_path, monkeypatch):
    silent = tmp_path / "silent.wav"
    with wave.open(str(silent), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(44100)
        wf.writeframes(b"\x00\x00\x00\x00" * 4)
    assert audio_receipt.wav_nonzero_frames(silent) == 0

    loud = tmp_path / "loud.wav"
    with wave.open(str(loud), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(44100)
        wf.writeframes(b"\x00\x00\x00\x00" + b"\x01\x00\xff\xff" * 3)
    assert audio_receipt.wav_nonzero_frames(loud) == 3
    assert audio_receipt.wav_nonzero_frames(tmp_path / "missing.wav") is None

    mp3 = tmp_path / "out.mp3"
    mp3.write_bytes(b"ID3")
    seen_timeouts: list[float | None] = []

    def _fake_run(cmd, **kwargs):
        seen_timeouts.append(kwargs.get("timeout"))
        if cmd[0] == "/usr/bin/afinfo":
            return SimpleNamespace(returncode=0, stdout="File type ID: MPG3\n", stderr="")
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    monkeypatch.setattr(audio_receipt.subprocess, "run", _fake_run)
    res = audio_receipt.verify_encoded_audio(mp3, loud, timeout=25.0)
    assert seen_timeouts == [25.0, 25.0]
    assert res["afinfo_rc"] == 0
    assert res["afconvert_rc"] == 0
    assert res["wav_nonzero_frames"] == 3
    assert res["wav_sha256"] == hashlib.sha256(loud.read_bytes()).hexdigest()


def test_score_playback_window_pass_fail_and_unmeasured(tmp_path):
    pcm = tmp_path / "audio.pcm"
    pcm.write_bytes(b"\x00\x00\x00\x00" + b"\x01\x00\xff\xff" * 4)
    log = "\n".join(
        [
            "Using SDL/disk audio output",
            "Audio: 44100 Hz, 16-bit, 2 ch, 4096 frames/block",
            "[AUDIO-OUT] burst=1 start_ms=10 end_ms=20 src_frames=100 out_frames=100 peak=100 sources=native audible=1",
            "[AUDIO-OUT] burst=2 start_ms=900 end_ms=910 src_frames=50 out_frames=50 peak=0 sources=native audible=0",
            "[AUDIO-OUT] when=exit frames=150 out_nonsilent=100 peak=100 device_open=1 driver=sdl3",
        ]
    )
    ok = audio_receipt.score_playback_window(log, pcm, 2, 3)
    assert ok["verdict"] == "PASS"
    assert ok["window_audible_bursts"] == 1
    assert ok["pcm_nonzero_frames"] == 4

    silent_window = audio_receipt.score_playback_window(log, pcm, 3, 4)
    assert silent_window["verdict"] == "FAIL"

    unm = audio_receipt.score_playback_window("no audio exit", pcm, 0, 1)
    assert unm["verdict"] == "UNMEASURED"
