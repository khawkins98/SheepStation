"""Offline unit tests for #1041's SDL2/SDL3 audio journey's PCM/phase logic.

No emulator, no assets, no GUI -- these exercise pure functions against
synthesized PCM and log fixtures, the same "no boot needed" contract every
other file in this directory follows (see test_finder_presentation.py).
"""
import struct
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_newworld_audio as audio
from test_newworld_benchmark import (  # noqa: F401 -- shared real lease fixture
    action_exit_scenario, owned_slot,
)


def _be16(*values: int) -> bytes:
    return b"".join(struct.pack(">h", v) for v in values)


def test_parse_audio_format_reads_the_real_log_line():
    log = ("boot noise\n"
           "Audio: 44100 Hz, 16-bit, 2 ch, 2048 frames/block, ring 262144 bytes\n"
           "more noise\n")
    assert audio.parse_audio_format(log) == {"rate": 44100, "bits": 16, "channels": 2}


def test_parse_audio_format_absent_returns_none():
    assert audio.parse_audio_format("no audio line here\n") is None


def test_sample_width_rejects_unknown_bit_depth():
    assert audio.sample_width_for(16) == 2
    assert audio.sample_width_for(8) == 1
    with pytest.raises(audio.AudioJourneyError):
        audio.sample_width_for(24)


def test_pcm_slice_stats_silence_is_near_zero_rms(tmp_path):
    path = tmp_path / "silence.pcm"
    path.write_bytes(_be16(0, 0, 0, 0, 1, -1, 0, 0))  # a little quantization jitter
    rms, nonzero_fraction = audio.pcm_slice_stats(path, 0, path.stat().st_size, width=2)
    assert rms < audio.SILENCE_RMS_MAX
    assert nonzero_fraction < 0.5


def test_pcm_slice_stats_tone_is_well_above_silence_ceiling(tmp_path):
    path = tmp_path / "tone.pcm"
    path.write_bytes(_be16(*([8000, -8000] * 50)))
    rms, nonzero_fraction = audio.pcm_slice_stats(path, 0, path.stat().st_size, width=2)
    assert rms > audio.NONSILENCE_RMS_MIN
    assert nonzero_fraction == 1.0


def test_pcm_slice_stats_only_reads_the_requested_byte_range(tmp_path):
    path = tmp_path / "mixed.pcm"
    silence = _be16(*([0] * 20))
    tone = _be16(*([9000, -9000] * 20))
    path.write_bytes(silence + tone)
    silence_rms, _ = audio.pcm_slice_stats(path, 0, len(silence), width=2)
    tone_rms, _ = audio.pcm_slice_stats(path, len(silence), len(silence) + len(tone), width=2)
    assert silence_rms < audio.SILENCE_RMS_MAX
    assert tone_rms > audio.NONSILENCE_RMS_MIN


def test_pcm_slice_stats_empty_range_is_silence_not_a_crash(tmp_path):
    path = tmp_path / "empty.pcm"
    path.write_bytes(_be16(9000, -9000))
    rms, nonzero_fraction = audio.pcm_slice_stats(path, 4, 4, width=2)
    assert rms == 0.0 and nonzero_fraction == 0.0


def test_pcm_slice_stats_odd_trailing_byte_is_truncated_not_misread(tmp_path):
    path = tmp_path / "odd.pcm"
    path.write_bytes(_be16(9000, -9000) + b"\x7f")  # one dangling byte, no full sample
    rms, _ = audio.pcm_slice_stats(path, 0, path.stat().st_size, width=2)
    assert rms > audio.NONSILENCE_RMS_MIN  # the two whole samples still score, the odd byte is dropped


def _census_line(driver: str, t_ms: int, calls: int, accepted: int) -> str:
    return (f"[AUDIO-NATIVE-CENSUS] driver={driver} t_ms={t_ms} calls={calls} "
            f"accepted={accepted} reject={{}} callbacks=1 ring_readable=0 muted=0")


def test_native_census_totals_is_a_within_range_delta():
    lines = [
        "boot",
        _census_line("sdl2", 100, 10, 8),   # before the window (idx 1)
        "phase marker A",                    # idx 2 -- since_line
        _census_line("sdl2", 200, 15, 12),   # in range, superseded by the next sample
        _census_line("sdl2", 300, 20, 18),   # in range, the LAST sample before upto_line
        "phase marker B",                    # idx 5 -- upto_line
        _census_line("sdl2", 400, 25, 22),   # after the window: must not count
    ]
    log = "\n".join(lines) + "\n"
    calls_delta, accepted_delta = audio.native_census_totals(log, since_line=2, upto_line=5)
    # base = the sample immediately BEFORE since_line (10, 8); last-in-range = (20, 18)
    assert (calls_delta, accepted_delta) == (10, 10)


def test_native_census_totals_no_sample_in_range_is_zero_not_a_guess():
    lines = ["boot", _census_line("sdl2", 100, 10, 8), "marker"]
    log = "\n".join(lines) + "\n"
    assert audio.native_census_totals(log, since_line=2, upto_line=2) == (0, 0)


def _underrun_line(u, r, when="periodic"):
    return (f"[AUDIO] underruns={u} refills={r} idle_refills=3 short_bytes={u * 100} "
            f"short_ms={u * 0.6:.1f} callbacks={r + 3} driver=sdl3 when={when}")


def test_underrun_totals_is_a_within_range_delta_and_none_when_absent():
    log = "\n".join(["boot", _underrun_line(1, 10), "x", _underrun_line(2, 30),
                     _underrun_line(5, 60), "y"])
    assert audio.underrun_totals(log, since_line=2, upto_line=5) == (4, 50)
    assert audio.underrun_totals(log, since_line=5, upto_line=6) is None
    assert audio.underrun_totals("no receipts\n", 0, 1) is None


def test_underrun_receipt_reports_last_line_and_unmeasured_when_absent():
    log = "\n".join([_underrun_line(2, 30), _underrun_line(7, 90, when="exit")])
    rec = audio.underrun_receipt(log)
    assert rec["measured"] is True
    assert (rec["underruns"], rec["refills"], rec["when"]) == (7, 90, "exit")
    assert rec["short_ms"] == 4.2
    missing = audio.underrun_receipt("Audio: 44100 Hz, 16-bit, 2 ch\n")
    assert missing["measured"] is False and "underruns" not in missing


def test_evaluate_phase_silence_pass_and_fail(tmp_path):
    path = tmp_path / "p.pcm"
    path.write_bytes(_be16(*([0] * 10)))
    ok = audio.evaluate_phase("pre_play", (0, path.stat().st_size), path, width=2,
                              expect_silence=True, calls_delta=0, accepted_delta=0,
                              require_refill=False)
    assert ok.ok

    path2 = tmp_path / "p2.pcm"
    path2.write_bytes(_be16(*([9000, -9000] * 10)))
    fail = audio.evaluate_phase("pre_play", (0, path2.stat().st_size), path2, width=2,
                                expect_silence=True, calls_delta=0, accepted_delta=0,
                                require_refill=False)
    assert not fail.ok and "silence ceiling" in fail.reason


def test_evaluate_phase_mute_requires_refill_counters_to_advance(tmp_path):
    path = tmp_path / "mute.pcm"
    path.write_bytes(_be16(*([0] * 10)))  # correctly silent
    stalled = audio.evaluate_phase("mute", (0, path.stat().st_size), path, width=2,
                                   expect_silence=True, calls_delta=0, accepted_delta=0,
                                   require_refill=True)
    assert not stalled.ok
    assert "refill" in stalled.reason

    advancing = audio.evaluate_phase("mute", (0, path.stat().st_size), path, width=2,
                                     expect_silence=True, calls_delta=5, accepted_delta=5,
                                     require_refill=True)
    assert advancing.ok


def test_evaluate_phase_nonsilence_pass_and_fail(tmp_path):
    tone = tmp_path / "tone.pcm"
    tone.write_bytes(_be16(*([9000, -9000] * 10)))
    ok = audio.evaluate_phase("play", (0, tone.stat().st_size), tone, width=2,
                              expect_silence=False, calls_delta=1, accepted_delta=1,
                              require_refill=False)
    assert ok.ok

    silence = tmp_path / "silence.pcm"
    silence.write_bytes(_be16(*([0] * 10)))
    fail = audio.evaluate_phase("play", (0, silence.stat().st_size), silence, width=2,
                                expect_silence=False, calls_delta=1, accepted_delta=1,
                                require_refill=False)
    assert not fail.ok and "non-silence floor" in fail.reason


def test_preflight_reports_missing_disks_by_name(monkeypatch, tmp_path):
    missing_boot = tmp_path / "no-such-boot.dsk"
    missing_apps = tmp_path / "no-such-apps.dsk"
    monkeypatch.setenv("NS_E2E_NEWWORLD_BOOT", str(missing_boot))
    monkeypatch.setenv("NS_E2E_APPSDISK", str(missing_apps))
    reason = audio.preflight_assets()
    assert reason is not None and str(missing_boot) in reason


def test_preflight_passes_when_both_disks_exist(monkeypatch, tmp_path):
    boot = tmp_path / "boot.dsk"
    apps = tmp_path / "apps.dsk"
    boot.write_bytes(b"x")
    apps.write_bytes(b"x")
    monkeypatch.setenv("NS_E2E_NEWWORLD_BOOT", str(boot))
    monkeypatch.setenv("NS_E2E_APPSDISK", str(apps))
    assert audio.preflight_assets() is None


def test_audio_journey_error_carries_phase_and_observable():
    exc = audio.AudioJourneyError("boot", "ERROR: SDL_CreateWindow failed: ")
    assert exc.phase == "boot"
    assert exc.observable == "ERROR: SDL_CreateWindow failed: "
    assert "boot" in str(exc)


@pytest.mark.parametrize("terminal", [False, True])
@pytest.mark.parametrize("when", ["before", "during", "during_error"])
def test_pcm_read_refuses_replacement(owned_slot, terminal, when):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    if terminal:
        proc.code = 0
        processes.clear()
    calls = []
    def replace():
        fields["start"] = "101"
        publish()
    def read():
        calls.append("read")
        replace()
        if when == "during_error":
            raise OSError("read failed")
        return "must not score"
    if when == "before":
        replace()
    with pytest.raises(audio.LifecycleLeaseError, match="rolled over"):
        audio._owned_read(runner, read)
    assert calls == ([] if when == "before" else ["read"])


@pytest.mark.parametrize("terminal", [False, True])
def test_pcm_read_accepts_original_live_or_exited_guest(owned_slot, terminal):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    if terminal:
        proc.code = 0
        processes.clear()
    assert audio._owned_read(runner, lambda: b"owned PCM") == b"owned PCM"


@pytest.mark.parametrize("close_fails", [False, True])
def test_connection_rollover_closes_local_socket(owned_slot, close_fails):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    closed = []
    def close():
        closed.append(True)
        if close_fails:
            raise OSError("socket close failed")
    def connect():
        fields["start"] = "101"
        publish()
        return SimpleNamespace(close=close)
    with pytest.raises(audio.LifecycleLeaseError):
        audio._owned_client(runner, connect)
    assert closed == [True]


@pytest.mark.parametrize("loss", ["missing_lease", "dead_guest"])
def test_connection_refuses_identity_loss_before_open(owned_slot, loss):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    if loss == "missing_lease":
        runner.guard.identity.lease_path.unlink()
    else:
        processes.pop(103)
    with pytest.raises(audio.LifecycleLeaseError):
        audio._owned_client(runner, lambda: pytest.fail("opened unowned connection"))


@pytest.fixture
def audio_journey(owned_slot, monkeypatch, tmp_path):
    """Synthetic guest journey, but real SlotRunner discovery and lease guards."""
    runner, proc, fields, processes, publish = owned_slot
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    events = []
    def temporary_work(**kwargs):
        work = tmp_path / "private-work"
        work.mkdir()
        return str(work)
    monkeypatch.setattr(audio.tempfile, "mkdtemp", temporary_work)
    original_start = runner.start
    def start():
        original_start()
        (runner.run_dir / "boot.log").write_text(
            "Audio: 44100 Hz, 16-bit, 2 ch, 2048 frames/block, ring 262144 bytes\n")
    runner.start = start
    def finish(*args):
        runner.verify()
        proc.code = 0
        processes.clear()
        return 0
    runner.wait = finish
    def terminate():
        if runner.is_running():
            try:
                finish()
            except audio.LifecycleLeaseError:
                events.append("cleanup-refused")
    runner.terminate = terminate
    runner.request_shutdown = lambda: runner.action(lambda: events.append("shutdown"))
    def make_runner(**kwargs):
        runner.dump_dir = kwargs["dump_dir"]
        Path(kwargs["extra_env"]["SDL_AUDIO_DISK_OUTPUT_FILE"]).write_bytes(b"\x00\x00" * 100)
        return runner
    monkeypatch.setattr(audio, "SlotRunner", make_runner)
    # #2196: the synthetic capture is a fixed 200 bytes, so every window is empty; score
    # it unguarded and skip the idle pre-play wait so the lease tests stay fast.
    monkeypatch.setattr(audio, "SILENCE_GUARD_S", 0.0)
    monkeypatch.setattr(audio, "PRE_PLAY_S", 0.0)
    monkeypatch.setattr(audio, "_build_media", lambda media, apps: media)
    monkeypatch.setattr(audio, "_validated_asset_sha", lambda *a: "fixture")
    monkeypatch.setattr(audio.drive, "_await_boot_ready", lambda *a: True)
    monkeypatch.setattr(audio.drive, "_await_ready", lambda *a: True)
    monkeypatch.setattr(audio.drive, "clean_shutdown", lambda *a: True)
    monkeypatch.setattr(audio.rpc, "socket_path_from_log", lambda *a: "fixture.sock")
    monkeypatch.setattr(audio, "validate_launch_provenance", lambda *a: (None, {}))
    class Client:
        def key(self, key):
            events.append(key)
        def invoke_int32(self, method, value):
            events.append((method, value))
        def close(self):
            events.append("close")
    monkeypatch.setattr(audio.session.SlotRunner, "attach_console", lambda *_a, **_kw: Client())
    monkeypatch.setattr(audio.rpc.RpcClient, "connect", lambda *a: Client())
    monkeypatch.setattr(audio, "_launch", lambda r, v, *a: v.key("launch"))
    monkeypatch.setattr(audio, "_quit", lambda r, v, *a: v.key("quit"))
    # PCM threshold correctness is covered above. Here scoring is a sentinel
    # that must never be published when any input loses its lease.
    def score(name, byte_range, *args):
        events.append("score")
        return audio.PhaseResult(name, byte_range, 0, 0, True, 0, 0, True)
    monkeypatch.setattr(audio, "evaluate_phase", score)
    def replace():
        fields["start"] = "101"
        publish()
    def run():
        return audio.run_backend(runner.guard.expected_binary if runner.guard else
                                 Path(fields["binary"]), "sdl3", artifacts, 0, 3, 120)
    return SimpleNamespace(runner=runner, proc=proc, fields=fields, processes=processes,
                           artifacts=artifacts, events=events, replace=replace, run=run)


def test_owned_audio_journey_and_environment_restore(audio_journey, monkeypatch):
    journey = audio_journey
    monkeypatch.setenv("NS_SLOT_BINARY", "previous-value")
    result = journey.run()
    assert result["verdict"] == "PASS"
    assert len(result["phases"]) == 5
    assert (journey.artifacts / "capture.pcm").stat().st_size == 200
    assert audio.os.environ["NS_SLOT_BINARY"] == "previous-value"
    assert "retained_work_dir" not in result


def test_media_preparation_failure_still_restores_environment(audio_journey, monkeypatch):
    def fail(*args):
        raise OSError("media unavailable")
    monkeypatch.setattr(audio, "_build_media", fail)
    monkeypatch.setenv("NS_SLOT_BINARY", "previous-value")
    result = audio_journey.run()
    assert result["verdict"] == "UNMEASURED"
    assert audio.os.environ["NS_SLOT_BINARY"] == "previous-value"
    assert "retained_work_dir" not in result


@pytest.mark.parametrize("boundary", ["vnc_connect", "vnc_action", "rpc_connect",
    "rpc_action", "pcm_mark", "terminal_copy", "terminal_launch", "pcm_score", "final_capture"])
def test_audio_journey_refuses_rollover_at_each_boundary(audio_journey, monkeypatch, boundary):
    journey = audio_journey
    def wrap(owner, name):
        original = getattr(owner, name)
        def rollover(*args, **kwargs):
            value = original(*args, **kwargs)
            journey.replace()
            return value
        monkeypatch.setattr(owner, name, rollover)
    if boundary == "vnc_connect":
        wrap(audio.session.SlotRunner, "attach_console")
    elif boundary == "vnc_action":
        # Lease changes inside a client operation, before its result returns.
        class Client:
            def key(self, key):
                journey.replace()
            def close(self):
                pass
        monkeypatch.setattr(audio.session.SlotRunner, "attach_console", lambda *_a, **_kw: Client())
    elif boundary == "rpc_connect":
        wrap(audio.rpc.RpcClient, "connect")
    elif boundary == "rpc_action":
        class Client:
            def invoke_int32(self, *args):
                journey.replace()
            def close(self):
                pass
        monkeypatch.setattr(audio.rpc.RpcClient, "connect", lambda *a: Client())
    elif boundary == "pcm_mark":
        wrap(audio, "_launch")
    elif boundary == "terminal_copy":
        wrap(journey.runner, "copy_artifacts")
    elif boundary == "terminal_launch":
        wrap(journey.runner, "launch_metadata")
    elif boundary == "pcm_score":
        wrap(audio, "evaluate_phase")
    elif boundary == "final_capture":
        wrap(Path, "read_bytes")
    result = journey.run()
    assert result["verdict"] == "FATAL-HARNESS"
    assert "phases" not in result
    assert json.loads((journey.artifacts / "refusal.json").read_text())["verdict"] == "FATAL-HARNESS"
    assert Path(result["retained_work_dir"]).is_dir()
    if journey.runner.is_running():
        assert "cleanup-refused" in journey.events


def test_rpc_close_error_cannot_mask_refusal(audio_journey, monkeypatch):
    journey = audio_journey
    class Client:
        def invoke_int32(self, *args):
            journey.replace()
        def close(self):
            raise OSError("socket close failed")
    monkeypatch.setattr(audio.rpc.RpcClient, "connect", lambda *a: Client())
    assert journey.run()["verdict"] == "FATAL-HARNESS"


def test_cleanup_refusal_invalidates_score_and_restores_environment(audio_journey, monkeypatch):
    def refuse():
        raise audio.LifecycleLeaseError("cleanup identity lost")
    monkeypatch.setattr(audio_journey.runner, "terminate", refuse)
    monkeypatch.setenv("NS_SLOT_BINARY", "previous-value")
    result = audio_journey.run()
    assert result["verdict"] == "FATAL-HARNESS"
    assert "phases" not in result
    assert Path(result["retained_work_dir"]).is_dir()
    assert audio.os.environ["NS_SLOT_BINARY"] == "previous-value"


@pytest.mark.parametrize("scenario,verdict", [
    ("guest_exit", "FAIL"),
    ("rollover", "FATAL-HARNESS"),
    ("foreign_binary", "FATAL-HARNESS"),
    ("successor", "FATAL-HARNESS"),
])
def test_audio_action_refusal_is_classified(audio_journey, owned_slot, monkeypatch,
                                            scenario, verdict):
    """#1879: our own guest exiting during a live VNC action is a guest FAIL.

    Identity loss -- rollover, a foreign binary, or a successor that takes the
    slot during the settle -- stays FATAL-HARNESS with no phase scores, and
    no successor file is read.
    """
    journey = audio_journey
    trigger, state = action_exit_scenario(owned_slot, scenario, monkeypatch)
    class Client:
        def key(self, key):
            journey.events.append(key)
            if key == "launch":
                trigger()
        def invoke_int32(self, *args):
            journey.events.append(args)
        def close(self):
            pass
    monkeypatch.setattr(audio.session.SlotRunner, "attach_console", lambda *_a, **_kw: Client())
    result = journey.run()
    assert result["verdict"] == verdict
    assert "phases" not in result
    # The launch key was the last thing sent: no mute RPC, quit or shutdown.
    # ("cleanup-refused" is the fixture's record of a refused terminate.)
    assert [event for event in journey.events if event != "cleanup-refused"] == ["launch"]
    if verdict == "FAIL":
        assert result["failed_phase"] == "guest-exit"
        assert result["slot_outcome"]["exit"] == 70
        assert result["slot_outcome"]["timed_out"] is False
        assert not (journey.artifacts / "refusal.json").exists()
        assert (journey.artifacts / "emulator.log").is_file()
        # The pinned pair was re-validated exited, so private media may go.
        assert "retained_work_dir" not in result
    else:
        assert "slot_outcome" not in result
        assert json.loads((journey.artifacts / "refusal.json").read_text())["verdict"] == verdict
        assert Path(result["retained_work_dir"]).is_dir()
    if state["successor"] is not None:
        assert not [p for p in state["opened"] if state["successor"] in (p, *p.parents)]


def test_relay_exit_with_live_orphans_retains_media(audio_journey, monkeypatch):
    journey = audio_journey
    monkeypatch.setattr(audio.drive, "_await_boot_ready", lambda *args: None)
    def relay_only_exit():
        journey.proc.code = -9
        journey.processes.pop(101)
        journey.processes[102]["ppid"] = 1
    monkeypatch.setattr(journey.runner, "terminate", relay_only_exit)
    result = journey.run()
    assert result["verdict"] == "FATAL-HARNESS"
    assert "not a descendant" in result["observable"]
    assert Path(result["retained_work_dir"]).is_dir()
    assert "phases" not in result


def test_cli_refuses_to_overwrite_prior_evidence(tmp_path):
    prior = tmp_path / "result.json"
    prior.write_text("original evidence")
    assert audio.main(["--binary", str(tmp_path / "SheepShaver"), "--backend", "sdl3",
                       "--artifact-dir", str(tmp_path)]) == 4
    assert prior.read_text() == "original evidence"


def test_cli_lease_refusal_is_exit_four(monkeypatch, tmp_path):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"fixture")
    monkeypatch.setattr(audio, "preflight_assets", lambda: None)
    monkeypatch.setattr(audio.subprocess, "run", lambda *a, **k:
                        SimpleNamespace(stdout="libSDL3.dylib\n"))
    monkeypatch.setattr(audio, "run_backend", lambda *a: {"verdict": "FATAL-HARNESS"})
    monkeypatch.setattr(audio, "git_revision", lambda: "fixture")
    assert audio.main(["--binary", str(binary), "--backend", "sdl3",
                       "--artifact-dir", str(tmp_path / "artifacts")]) == 4


# ---- #2196: phase windows score the phase they name --------------------------------
def test_guarded_range_trims_both_ends_frame_aligned():
    assert audio.guarded_range((0, 1000), 100, 4) == (100, 900)
    assert audio.guarded_range((0, 1000), 102, 4) == (100, 900)   # guard rounds down to a frame


def test_guarded_range_too_short_is_none_not_a_pass():
    assert audio.guarded_range((0, 150), 100, 4) is None
    assert audio.guarded_range((0, 0), 4, 4) is None
    assert audio.guarded_range((5, 5), 0, 4) == (5, 5)   # zero guard: unchanged


def test_guard_excludes_an_unmuted_tail_that_would_fail_the_ceiling(tmp_path):
    # 5 s window at 1 kHz mono s16 with 50 ms of loud tail at each boundary: unguarded it
    # fails the 40.0 ceiling; with the guard it scores the muted interior as silence.
    import struct
    rate, width = 1000, 2
    loud = struct.pack(">h", 13000) * 50
    quiet = b"\0\0" * 4900
    path = tmp_path / "cap.pcm"
    path.write_bytes(loud + quiet + loud)
    whole = (0, path.stat().st_size)
    assert not audio.evaluate_phase("mute", whole, path, width=width, expect_silence=True,
                                    calls_delta=1, accepted_delta=1, require_refill=False).ok
    guard = int(audio.SILENCE_GUARD_S * rate) * width
    trimmed = audio.guarded_range(whole, guard, width)
    assert audio.evaluate_phase("mute", trimmed, path, width=width, expect_silence=True,
                                calls_delta=1, accepted_delta=1, require_refill=False).ok


def test_marks_are_taken_at_the_start_of_each_phase():
    # Source-order contract: each phase's mark precedes the action that phase names.
    src = (Path(audio.__file__)).read_text()
    order = [src.index(tok) for tok in (
        'mark("pre_play")', 'time.sleep(PRE_PLAY_S)', 'mark("play")', "_launch(runner",
        'mark("mute")', "invoke_int32(rpc.METHOD_AUDIO_MUTE, 1)", 'mark("unmute")',
        "invoke_int32(rpc.METHOD_AUDIO_MUTE, 0)", 'mark("completion")', "_quit(runner")]
    assert order == sorted(order)
