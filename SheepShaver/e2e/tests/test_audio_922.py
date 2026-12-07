"""#2087: offline rows for the 9.2.2 audio-out gate (run_audio_922.py).

The log lines are copied from real runs on 2026-10-22 (universal 9.2.2 installer / v02.28 /
hybrid VM declined; evidence /Users/Shared/macemu/dumps/audio-922-20261022/): m1 is the PASS
arm, m2 the default host-quiet arm whose beep was silenced, m4 plain `make e2e` (nosound true).
"""
import array
import json
from pathlib import Path
from types import SimpleNamespace

import run_audio_922 as audio

DISK = "Using SDL/disk audio output"
FMT = "Audio: 44100 Hz, 16-bit, 2 ch, 4096 frames/block"
READY = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1118 (18.6s)"
POWER = "[BOOT] host shutdown requested — ADB Power key down"
BURST_AUDIBLE = ("[AUDIO-OUT] burst=1 start_ms=22686 end_ms=22900 src_frames=10134 out_frames=10134 "
                 "peak=25498 sources=native, audible=1 rate=44100 ch=2 driver=sdl3")
BURST_SILENCED = ("[AUDIO-OUT] burst=1 start_ms=23851 end_ms=24064 src_frames=10134 out_frames=0 "
                  "peak=0 sources=native, audible=0 rate=44100 ch=2 driver=sdl3")
EXIT_AUDIBLE = ("[AUDIO-OUT] when=exit frames=999424 out_nonsilent=10134 peak=25498 hle_nonsilent=0 "
                "native_nonsilent=10134 suppressed=0 bursts=1 audible_bursts=1 rate=44100 ch=2 "
                "device_open=1 driver=sdl3")
EXIT_SILENCED = ("[AUDIO-OUT] when=exit frames=1050624 out_nonsilent=0 peak=0 hle_nonsilent=0 "
                 "native_nonsilent=10134 suppressed=10134 bursts=1 audible_bursts=0 rate=44100 ch=2 "
                 "device_open=1 driver=sdl3")
EXIT_CLOSED = ("[AUDIO-OUT] when=exit frames=0 out_nonsilent=0 peak=0 hle_nonsilent=0 native_nonsilent=0 "
               "suppressed=0 bursts=0 audible_bursts=0 rate=0 ch=0 device_open=0 driver=sdl3")


def log(*lines):
    return "\n".join(lines) + "\n"


def test_pass_needs_receipt_and_pcm_to_agree():
    r = audio.score(log(DISK, FMT, READY, POWER, BURST_AUDIBLE, EXIT_AUDIBLE), 10184)
    assert r["verdict"] == "PASS", r
    assert r["bursts"][0]["phase"] == "shutdown-alert"
    assert r["pre_ready_bursts"] == 0


def test_silenced_alert_is_fail():
    r = audio.score(log(DISK, FMT, READY, POWER, BURST_SILENCED, EXIT_SILENCED), 0)
    assert r["verdict"] == "FAIL" and "audible=0" in r["reasons"][0]


def test_no_alert_sound_is_fail():
    r = audio.score(log(DISK, FMT, READY, POWER, EXIT_SILENCED), 0)
    assert r["verdict"] == "FAIL" and "no native sound" in r["reasons"][0]


def test_burst_before_power_key_does_not_count():
    finder_burst = BURST_AUDIBLE
    r = audio.score(log(DISK, FMT, READY, finder_burst, POWER, EXIT_AUDIBLE), 10184)
    assert r["verdict"] == "FAIL" and r["bursts"][0]["phase"] == "finder"


def test_pcm_disagreement_is_fail():
    for pcm in (0, 5000):
        r = audio.score(log(DISK, FMT, READY, POWER, BURST_AUDIBLE, EXIT_AUDIBLE), pcm)
        assert r["verdict"] == "FAIL" and "disagree" in r["reasons"][0], pcm


def test_missing_pieces_are_unmeasured_never_pass():
    cases = {
        "no receipt": (log(DISK, FMT, READY, POWER, BURST_AUDIBLE), 10184),
        "device closed": (log(READY, POWER, EXIT_CLOSED), None),
        "not disk driver": (log("Using SDL/coreaudio audio output", FMT, READY, POWER,
                                BURST_AUDIBLE, EXIT_AUDIBLE), None),
        "no power key": (log(DISK, FMT, READY, BURST_AUDIBLE, EXIT_AUDIBLE), 10184),
        "no ready": (log(DISK, FMT, POWER, BURST_AUDIBLE, EXIT_AUDIBLE), 10184),
        "no pcm": (log(DISK, FMT, READY, POWER, BURST_AUDIBLE, EXIT_AUDIBLE), None),
    }
    for name, (text, pcm) in cases.items():
        assert audio.score(text, pcm)["verdict"] == "UNMEASURED", name


def test_pcm_count_is_byte_order_free(tmp_path):
    path = tmp_path / "c.pcm"
    frames = array.array("h", [0, 0, 0x0100, 0, 0, 0, 0, -2])  # 4 stereo frames, 2 non-zero
    path.write_bytes(frames.tobytes())
    assert audio.pcm_nonzero_frames(path, 2, 16) == 2
    frames.byteswap()
    path.write_bytes(frames.tobytes())
    assert audio.pcm_nonzero_frames(path, 2, 16) == 2
    path.write_bytes(frames.tobytes() + b"\x01")  # a trailing partial frame is ignored
    assert audio.pcm_nonzero_frames(path, 2, 16) == 2


def test_non_empty_artifact_dir_is_refused(tmp_path):
    (tmp_path / "old").write_text("x")
    assert audio.main(["--artifact-dir", str(tmp_path)]) == audio.EXIT_UNMEASURED


def test_verdict_file_carries_the_child_window_state(tmp_path, monkeypatch):
    # #3672: a hidden run must be visible in audio-922.json, not only in the child's timing.json.
    def child(command, **_kw):
        nw_dir = Path(command[command.index("--artifact-dir") + 1])
        nw_dir.mkdir(parents=True)
        (nw_dir / "timing.json").write_text(json.dumps({
            "native_nvram": {"mode": "off"}, "window": "hidden (NS_SDL_HIDE_WINDOW=1)"}))
        return SimpleNamespace(returncode=0)

    monkeypatch.setattr(audio.subprocess, "run", child)
    out = tmp_path / "out"
    # The arm mismatch stops scoring early; the window state must still reach the record.
    assert audio.main(["--artifact-dir", str(out), "--native-nvram", "on"]) == audio.EXIT_UNMEASURED
    record = json.loads((out / "audio-922.json").read_text())
    assert record["verdict"] == "FATAL-HARNESS"
    assert record["window"] == "hidden (NS_SDL_HIDE_WINDOW=1)"
