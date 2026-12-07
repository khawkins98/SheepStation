#!/usr/bin/env python3
"""#1041: SDL2 (with an SDL3 positive control) native audio journey.

Boots `newworld-audio` (SDL_AUDIODRIVER=disk), launches a real audio-producing
guest workload, and retains phase-local evidence for pre-play (silence),
play (non-silence), host-injected mute (silence, but the native-buffer
admission/refill counters keep advancing), unmute/recovery (non-silence
again), completion (return to Finder), and authentic shutdown.

Reuses this repo's established pieces rather than inventing new ones:
  * SlotRunner / asset validation / provenance from run_newworld_benchmark.py
  * The pinball-smoke workload, its private-media preflight, launch and quit
    navigation from run_newworld_workload.py (already a proven, previously
    validated audio-producing workload -- see PR #1030's game-lifecycle-gate
    evidence). A SimpleText+Splash.mov workload was considered (does not need
    e2e-apps.dsk) but its CD-ROM volume/folder names were not independently
    confirmed live in this session; reusing pinball-smoke keeps the workload
    "declared" and "authentic" without guessing an unverified navigation path.
  * drive._await_boot_ready / _await_ready / clean_shutdown for the lifecycle
    contract (unchanged from every other NewWorld e2e gate in this repo).
  * The RPC_METHOD_AUDIO_MUTE host injection (added alongside this file) for
    mute/unmute -- NOT a guest control-panel click. See rpc.h's contract
    comment: this certifies the mute/drain contract at the HLE seam, and
    explicitly does NOT certify a guest UI click reaches the same setter.

Fails closed as UNMEASURED (exit 4) if the private workload disks are absent,
matching this repo's existing INCONCLUSIVE wrapper convention.
"""
from __future__ import annotations

import argparse
import array
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from contextlib import suppress
from pathlib import Path

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent

from run_newworld_benchmark import (  # noqa: E402
    LifecycleLeaseError, SlotRunner, classify_lease_refusal, file_sha256, git_revision,
    validate_launch_provenance, wait_for_port,
)
from run_newworld_workload import (  # noqa: E402
    DEFAULT_APPS, DEFAULT_BOOT_922, WORKLOADS,
    _build_media, _capture_state, _launch, _quit, _validated_asset_sha,
)
from sse2e import drive, fast_path, rpc, uidump  # noqa: E402
from sse2e.vnc import Vnc  # noqa: E402

AUDIO_PROFILE = "newworld-audio"
WORKLOAD_NAME = "pinball-smoke"
AUDIO_FORMAT_RE = re.compile(
    r"^Audio: (?P<rate>\d+) Hz, (?P<bits>\d+)-bit, (?P<channels>\d+) ch")
CENSUS_RE = re.compile(
    r"^\[AUDIO-NATIVE-CENSUS\] driver=(?P<driver>sdl[23]) t_ms=(?P<t_ms>\d+) "
    r"calls=(?P<calls>\d+) accepted=(?P<accepted>\d+)")
# #1938: the SDL3 device callback's underrun receipt (audio_sdl3.cpp).  Printed at exit and
# beside every periodic census sample.  REPORTED, NOT GATED: no threshold has been
# calibrated yet, and an SDL2 binary prints none (absent = unmeasured, never 0).
UNDERRUN_RE = re.compile(
    r"^\[AUDIO\] underruns=(?P<underruns>\d+) refills=(?P<refills>\d+) "
    r"idle_refills=(?P<idle_refills>\d+) short_bytes=(?P<short_bytes>\d+) "
    r"short_ms=(?P<short_ms>[0-9.]+) callbacks=(?P<callbacks>\d+) "
    r"driver=(?P<driver>\S+) when=(?P<when>\w+)")
POWERDOWN_MARKER = "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete."
# Threshold picked well above capture-format quantization noise (int16 LSB
# jitter) and well below any audible tone; see test_run_newworld_audio.py for
# the boundary cases this must separate.
SILENCE_RMS_MAX = 40.0
# #2196: seconds of idle Finder recorded before the launch, so `pre_play` is a real
# no-audio interval rather than the launch itself (Pinball plays audio as it opens).
PRE_PLAY_S = 3.0
# #2196: seconds trimmed from each end of a window expected to be SILENT. The mute RPC
# round trip and SDL stream buffering smear a phase boundary by tens to hundreds of ms;
# at RMS ~13000 even 50 ms of unmuted tail inside a 5 s window reads as rms ~1300, far
# over the 40.0 ceiling. Not established: that 0.75 s bounds every host's latency.
SILENCE_GUARD_S = 0.75
NONSILENCE_RMS_MIN = 200.0


class AudioJourneyError(RuntimeError):
    """A named, bounded failure -- carries which phase failed and why."""

    def __init__(self, phase: str, observable: str):
        super().__init__(f"{phase}: {observable}")
        self.phase = phase
        self.observable = observable


@dataclass
class PhaseSample:
    name: str
    wall_monotonic: float
    pcm_bytes: int
    log_lines: int


@dataclass
class PhaseResult:
    name: str
    byte_range: tuple[int, int]
    rms: float
    nonzero_fraction: float
    expect_silence: bool
    native_calls_delta: int
    native_accepted_delta: int
    ok: bool
    reason: str = ""
    # #1938: [AUDIO] underrun/refill deltas over the phase; None = no receipt in range
    # (unmeasured, e.g. an SDL2 binary), never 0.  Reported, not scored.
    underruns_delta: int | None = None
    refills_delta: int | None = None


def parse_audio_format(log_text: str) -> dict[str, int] | None:
    for line in log_text.splitlines():
        m = AUDIO_FORMAT_RE.match(line.strip())
        if m:
            return {"rate": int(m["rate"]), "bits": int(m["bits"]), "channels": int(m["channels"])}
    return None


def sample_width_for(bits: int) -> int:
    if bits == 16:
        return 2
    if bits == 8:
        return 1
    raise AudioJourneyError("format", f"unsupported PCM sample size {bits}-bit")


def native_census_totals(log_text: str, since_line: int, upto_line: int) -> tuple[int, int]:
    """Sum calls/accepted deltas across every periodic [AUDIO-NATIVE-CENSUS] sample
    in [since_line, upto_line). Counters are cumulative per-process, so the last
    sample in range minus the last sample before range is the phase delta; when
    no sample fell in range at all, report zero rather than guessing."""
    lines = log_text.splitlines()
    before = None
    after = None
    for idx, line in enumerate(lines):
        m = CENSUS_RE.match(line.strip())
        if not m:
            continue
        if idx < since_line:
            before = m
        elif idx < upto_line:
            after = m
    if after is None:
        return 0, 0
    base_calls = int(before["calls"]) if before else 0
    base_accepted = int(before["accepted"]) if before else 0
    return int(after["calls"]) - base_calls, int(after["accepted"]) - base_accepted


def underrun_totals(log_text: str, since_line: int,
                    upto_line: int) -> tuple[int, int] | None:
    """(underruns, refills) deltas across [since_line, upto_line) from the cumulative
    [AUDIO] receipts, the same last-in-range minus last-before-range rule as
    native_census_totals.  None when no receipt fell in range: unmeasured, not zero."""
    before = after = None
    for idx, line in enumerate(log_text.splitlines()):
        m = UNDERRUN_RE.match(line.strip())
        if not m:
            continue
        if idx < since_line:
            before = m
        elif idx < upto_line:
            after = m
    if after is None:
        return None
    base_u = int(before["underruns"]) if before else 0
    base_r = int(before["refills"]) if before else 0
    return int(after["underruns"]) - base_u, int(after["refills"]) - base_r


def underrun_receipt(log_text: str) -> dict[str, object]:
    """The run's final [AUDIO] receipt (the exit one when the process exited cleanly).
    ``measured`` is False when the log carries none, so a reader cannot take a missing
    receipt for zero underruns."""
    last = None
    for line in log_text.splitlines():
        m = UNDERRUN_RE.match(line.strip())
        if m:
            last = m
    if last is None:
        return {"measured": False,
                "reason": "no [AUDIO] underrun receipt in the log (SDL2 build, or a binary "
                          "before #1938)"}
    out: dict[str, object] = {"measured": True}
    for key, val in last.groupdict().items():
        if key in ("driver", "when"):
            out[key] = val
        elif key == "short_ms":
            out[key] = float(val)
        else:
            out[key] = int(val)
    return out


def _samples_be16(data: bytes) -> array.array:
    """Big-endian S16 samples (audio_sdl.cpp/audio_sdl3.cpp both emit AUDIO_S16MSB /
    SDL_AUDIO_S16BE -- see the format-line assertion in run_backend). array('h')
    is native-endian, so byteswap on a little-endian host (every mac this repo
    targets)."""
    samples = array.array("h")
    samples.frombytes(data)
    if sys.byteorder == "little":
        samples.byteswap()
    return samples


def pcm_slice_stats(pcm_path: Path, start: int, end: int, width: int) -> tuple[float, float]:
    """RMS and the fraction of nonzero samples over PCM bytes [start, end).
    No 'audioop' dependency: it was removed in Python 3.13 (PEP 594)."""
    if end <= start:
        return 0.0, 0.0
    with pcm_path.open("rb") as stream:
        stream.seek(start)
        data = stream.read(end - start)
    # Truncate to a whole number of samples; a disk-audio-driver write can land
    # mid-sample at a phase boundary sampled from wall-clock time.
    usable = len(data) - (len(data) % width)
    if usable <= 0:
        return 0.0, 0.0
    data = data[:usable]
    if width == 2:
        values = _samples_be16(data)
        zero = 0
    else:  # width == 1: unsigned 8-bit, midpoint (silence) is 128
        values = array.array("b", (b - 128 for b in data))
        zero = 0
    count = len(values)
    if count == 0:
        return 0.0, 0.0
    sum_sq = sum(v * v for v in values)
    rms = (sum_sq / count) ** 0.5
    nonzero = sum(1 for v in values if v != zero)
    return rms, nonzero / count


def guarded_range(byte_range: tuple[int, int], guard_bytes: int,
                  frame_bytes: int) -> tuple[int, int] | None:
    """Shrink a capture byte range by `guard_bytes` at each end, frame-aligned.

    Returns None when nothing is left, so a too-short silent window is reported as
    unmeasurable instead of silently passing on zero samples."""
    if guard_bytes <= 0:
        return byte_range   # no guard requested: score exactly what was marked
    frame = max(frame_bytes, 1)
    guard = (guard_bytes // frame) * frame
    start, end = byte_range[0] + guard, byte_range[1] - guard
    if end - start < frame:
        return None
    return (start, end)


def evaluate_phase(name: str, byte_range: tuple[int, int], pcm_path: Path, width: int,
                    expect_silence: bool, calls_delta: int, accepted_delta: int,
                    require_refill: bool) -> PhaseResult:
    rms, nonzero_fraction = pcm_slice_stats(pcm_path, byte_range[0], byte_range[1], width)
    if expect_silence:
        ok = rms <= SILENCE_RMS_MAX
        reason = "" if ok else f"rms={rms:.1f} exceeds silence ceiling {SILENCE_RMS_MAX}"
    else:
        ok = rms >= NONSILENCE_RMS_MIN
        reason = "" if ok else f"rms={rms:.1f} below non-silence floor {NONSILENCE_RMS_MIN}"
    if ok and require_refill and accepted_delta <= 0 and calls_delta <= 0:
        ok = False
        reason = "native-buffer admission/refill counters did not advance during this phase"
    return PhaseResult(
        name=name, byte_range=byte_range, rms=round(rms, 2),
        nonzero_fraction=round(nonzero_fraction, 4), expect_silence=expect_silence,
        native_calls_delta=calls_delta, native_accepted_delta=accepted_delta,
        ok=ok, reason=reason)


def preflight_assets() -> str | None:
    """Return a reason string if the private workload prerequisites are absent."""
    boot = Path(os.environ.get("NS_E2E_NEWWORLD_BOOT", str(DEFAULT_BOOT_922))).resolve()
    apps = Path(os.environ.get("NS_E2E_APPSDISK", str(DEFAULT_APPS))).resolve()
    if not boot.is_file():
        return f"NewWorld 9.2.2 boot disk is absent: {boot}"
    if not apps.is_file():
        return f"workload apps disk is absent: {apps}"
    return None


def run_backend(binary: Path, backend: str, artifacts: Path, mute_hold_s: float,
                 slot: int, boot_timeout: float) -> dict[str, object]:
    workload = WORKLOADS[WORKLOAD_NAME]
    dump_dir = artifacts / "ui"
    dump_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="ns-audio-"))
    media = work / "newworld-audio-workload.dsk"
    # The disk driver must never open another invocation's capture, even when
    # callers reuse an artifact directory. Publish only this private capture.
    pcm_path = work / "capture.pcm"

    apps = Path(os.environ.get("NS_E2E_APPSDISK", str(DEFAULT_APPS))).resolve()
    runner: SlotRunner | None = None
    vnc: Vnc | None = None
    client = None
    previous_binary = os.environ.get("NS_SLOT_BINARY")
    phases: list[PhaseSample] = []
    result: dict[str, object] = {
        "schema_version": 1,
        "backend": backend,
        "binary": str(binary),
        "workload": WORKLOAD_NAME,
    }

    def mark(name: str) -> None:
        size = _owned_read(runner, lambda: pcm_path.stat().st_size if pcm_path.exists() else 0)
        phases.append(PhaseSample(name=name, wall_monotonic=time.monotonic(),
                                   pcm_bytes=size, log_lines=len(runner.log_text().splitlines())))

    def refuse(exc: LifecycleLeaseError, record: dict[str, object] | None = None) -> None:
        # A late artifact refusal invalidates an earlier score too. Preserve
        # diagnostics, but never publish phase verdicts -- or a guest-exit
        # outcome (#1879) -- for an unowned input.
        result.pop("phases", None)
        result.pop("slot_outcome", None)
        result.update(verdict="FATAL-HARNESS", failed_phase="harness", observable=str(exc))
        record = record or {"verdict": "FATAL-HARNESS", "reason": str(exc)}
        if "guest_exit_refusal" in record:
            result["guest_exit_refusal"] = record["guest_exit_refusal"]
        (artifacts / "refusal.json").write_text(json.dumps(record, indent=2) + "\n")

    try:
        boot = _build_media(media, apps)
        boot_sha = _validated_asset_sha(boot, "NS_E2E_WORKLOAD_EXPECTED_BOOT_SHA256")
        apps_sha = _validated_asset_sha(apps, "NS_E2E_WORKLOAD_EXPECTED_APPS_SHA256")
        result["workload_media"] = {
            "boot_sha256": boot_sha, "apps_sha256": apps_sha,
            "apps_path": str(apps), "boot_path": str(boot),
        }
        runner = SlotRunner(
            media=media, dump_dir=dump_dir, slot=slot, profile=AUDIO_PROFILE,
            extra_env={
                "SDL_AUDIO_DISK_OUTPUT_FILE": str(pcm_path),
                "NS_M18_AUDIO_CENSUS": "1",
            },
            emulator_args=(), timeout=int(boot_timeout) + 120)
        # sheep boot (which SlotRunner shells out to) resolves its binary from
        # NS_SLOT_BINARY, defaulting to the repo's standard build path -- this
        # is the SAME override tools/ss-slot-boot.sh's own --binary flag sets,
        # so an SDL2 and an SDL3 build can be compared from the same worktree
        # without a rebuild between runs.
        os.environ["NS_SLOT_BINARY"] = str(binary)
        runner.start()
        boot_event = drive._await_boot_ready(runner, boot_timeout)
        if boot_event is None:
            log = runner.log_text()
            # Retain every matching line, not just the last: the terminal symptom
            # ("ERROR: SDL_CreateWindow failed") and its root cause (an earlier
            # "[VIDEO] main-thread window creation timed out") are two different
            # log lines, and a defect report naming only the symptom is not bounded.
            matches = [line for line in log.splitlines()
                       if "ERROR" in line or "[VIDEO]" in line or "FATAL" in line]
            observable = " | ".join(matches) if matches else "no boot banner"
            raise AudioJourneyError("boot", observable)
        port = runner.vnc_port()
        if port <= 0 or not runner.action(lambda: wait_for_port(port)):
            raise AudioJourneyError("boot", "Finder reached but VNC port never opened")
        vnc = _owned_client(runner, lambda: Vnc(port=port))
        if not drive._await_ready(runner, 90.0):
            raise AudioJourneyError("boot", "boot event fired but settled [READY] never arrived")
        audio_format = parse_audio_format(runner.log_text())
        if not audio_format:
            raise AudioJourneyError("boot", "no 'Audio: N Hz, N-bit, N ch' line in the boot log")
        result["audio_format"] = audio_format
        width = sample_width_for(audio_format["bits"])

        # #2196: each mark is taken at the START of the phase it names, and the scored
        # interval runs to the next mark. Before this, marks were taken at the END of each
        # step, so every label scored the following step: "pre_play" covered the launch
        # (Pinball's intro audio), "play" swallowed the mute hold, and "mute" scored the
        # unmuted hold -- the census showed muted=1 while the "mute" window was loud.
        mark("pre_play")
        time.sleep(PRE_PLAY_S)
        mark("play")
        _launch(runner, vnc, dump_dir, artifacts, workload)

        endpoint = rpc.socket_path_from_log(runner.log_text())
        if endpoint is None:
            raise AudioJourneyError("mute", "boot log omitted the RPC endpoint")
        client = _owned_client(runner, lambda: rpc.RpcClient.connect(endpoint))
        try:
            mark("mute")
            client.invoke_int32(rpc.METHOD_AUDIO_MUTE, 1)
            time.sleep(mute_hold_s)
            mark("unmute")
            client.invoke_int32(rpc.METHOD_AUDIO_MUTE, 0)
            time.sleep(mute_hold_s)
        finally:
            # Local socket cleanup must not replace a typed lease refusal
            # raised by invoke_int32 with an unrelated close error.
            with suppress(Exception):
                client.close()
            client = None

        mark("completion")
        _quit(runner, vnc, workload)
        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        log = runner.log_text()
        mark("shutdown")
        # #1938: recorded before the shutdown verdict so a failed run still carries it.
        result["audio_underruns"] = underrun_receipt(log)
        clean = code == 0 and drive.clean_shutdown(code, log)
        result["clean_shutdown"] = clean
        result["host_exit_code"] = code
        if not clean:
            raise AudioJourneyError(
                "shutdown",
                f"exit={code}, POWERDOWN marker present={POWERDOWN_MARKER in log}")

        if runner.run_dir is not None:
            runner.copy_artifacts(artifacts)
            launch = runner.launch_metadata()
            _, metadata = validate_launch_provenance(launch)
            result["provenance"] = {"experiment": metadata, "launch": launch}

        pcm_size = _owned_read(runner, lambda: pcm_path.stat().st_size if pcm_path.exists() else 0)
        result["pcm_bytes_total"] = pcm_size
        phase_specs = [
            ("pre_play", True, False), ("play", False, False),
            ("mute", True, True), ("unmute", False, False),
            ("completion", None, False),
        ]
        phase_results = []
        for idx, (name, expect_silence, require_refill) in enumerate(phase_specs):
            start_sample = phases[idx]
            end_sample = phases[idx + 1]
            calls_delta, accepted_delta = native_census_totals(
                log, start_sample.log_lines, end_sample.log_lines)
            under = underrun_totals(log, start_sample.log_lines, end_sample.log_lines)
            if expect_silence is None:
                # completion/return-to-Finder: not scored for silence either way,
                # only retained so the receipt names the byte range.
                phase_results.append(PhaseResult(
                    name=name, byte_range=(start_sample.pcm_bytes, end_sample.pcm_bytes),
                    rms=0.0, nonzero_fraction=0.0, expect_silence=False,
                    native_calls_delta=calls_delta, native_accepted_delta=accepted_delta,
                    ok=True, underruns_delta=None if under is None else under[0],
                    refills_delta=None if under is None else under[1]))
                continue
            scored = (start_sample.pcm_bytes, end_sample.pcm_bytes)
            if expect_silence:
                frame_bytes = width * audio_format["channels"]
                guard = int(SILENCE_GUARD_S * audio_format["rate"]) * frame_bytes
                trimmed = guarded_range(scored, guard, frame_bytes)
                if trimmed is None:
                    raise AudioJourneyError(
                        name, f"silent window {scored} is shorter than twice the "
                              f"{SILENCE_GUARD_S}s guard; nothing left to score")
                scored = trimmed
            phase = _owned_read(runner, lambda: evaluate_phase(
                name, scored, pcm_path, width,
                expect_silence, calls_delta, accepted_delta, require_refill))
            if under is not None:
                phase.underruns_delta, phase.refills_delta = under
            phase_results.append(phase)
        result["phases"] = [vars(p) for p in phase_results]
        failed = [p for p in phase_results if not p.ok]
        if failed:
            raise AudioJourneyError(failed[0].name, failed[0].reason)

        result["verdict"] = "PASS"
        return result
    except LifecycleLeaseError as exc:
        # #1879: our own guest exiting under a live VNC/RPC action (or the
        # live PCM mark read) is an audio-journey FAIL carrying the wrapper's
        # EXIT=/TIMED_OUT=, proven by the shared settle + pinned re-validation
        # in classify_lease_refusal.  Identity loss stays FATAL-HARNESS.  A
        # later refusal in `finally` still overrides this through refuse().
        record = classify_lease_refusal(runner, exc)
        if record["verdict"] != "FAIL":
            refuse(exc, record)
            return result
        result.pop("phases", None)
        result.update(verdict="FAIL", failed_phase="guest-exit",
                      observable=str(record["reason"]),
                      slot_outcome=record["slot_outcome"])
        return result
    except AudioJourneyError as exc:
        result["verdict"] = "FAIL"
        result["failed_phase"] = exc.phase
        result["observable"] = exc.observable
        return result
    except Exception as exc:  # noqa: BLE001 -- name it rather than crash with a traceback
        result["verdict"] = "UNMEASURED"
        result["failed_phase"] = "harness"
        result["observable"] = f"{type(exc).__name__}: {exc}"
        return result
    finally:
        if runner is not None and runner.run_dir is not None:
            try:
                (artifacts / "emulator.log").write_text(runner.log_text())
                capture = _owned_read(runner, lambda: pcm_path.read_bytes() if pcm_path.exists() else b"")
                (artifacts / "capture.pcm").write_bytes(capture)
            except LifecycleLeaseError as exc:
                refuse(exc)
            except Exception as exc:
                result["artifact_error"] = f"{type(exc).__name__}: {exc}"
                if result.get("verdict") == "PASS":
                    result.update(verdict="UNMEASURED", failed_phase="artifacts")
        if client is not None:
            try:
                client.close()
            except Exception:
                pass
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        cleanup_uncertain = False
        if runner is not None:
            try:
                runner.terminate()
                if runner.guard is not None:
                    # SIGKILL escalation can reap the relay before its wrapper
                    # and guest. Revalidate the complete pair before allowing
                    # media deletion; poll() alone does not prove guest exit.
                    runner.verify(require_live=runner.is_running())
                if runner.run_dir is not None and result.get("verdict") != "FATAL-HARNESS":
                    log_text = runner.log_text()
                    (artifacts / "emulator.log").write_text(log_text)
                    result["bootLogReceipts"] = fast_path.receipts(log_text, runner="newworld-audio")
            except LifecycleLeaseError as exc:
                refuse(exc)
            except Exception as exc:
                cleanup_uncertain = True
                result["cleanup_error"] = f"{type(exc).__name__}: {exc}"
                if result.get("verdict") == "PASS":
                    result.update(verdict="UNMEASURED", failed_phase="cleanup")
        if runner is not None and (runner.is_running() or cleanup_uncertain or
                                   result.get("verdict") == "FATAL-HARNESS"):
            # An exited relay alone cannot establish that a guest is dead
            # after identity loss. Retain the private files for inspection;
            # never unlink media under an uncertain or still-live owner.
            result["retained_work_dir"] = str(work)
        else:
            shutil.rmtree(work, ignore_errors=True)
        if previous_binary is None:
            os.environ.pop("NS_SLOT_BINARY", None)
        else:
            os.environ["NS_SLOT_BINARY"] = previous_binary


def _owned_read(runner: SlotRunner, callback):
    """Bracket PCM reads with the same lease contract as owned log reads.

    Terminal scoring permits the original exited guest, never a replacement.
    This is read-only: guest actions must still use the live-only action API.
    """
    require_live = runner.is_running()
    runner.verify(require_live=require_live)
    try:
        return callback()
    finally:
        runner.verify(require_live=require_live)


def _owned_client(runner: SlotRunner, connect):
    """Close a newly opened local socket if the post-connect lease check fails."""
    client = None

    def open_client():
        nonlocal client
        client = connect()
        return client

    try:
        return runner.guarded_client(runner.action(open_client))
    except BaseException:
        if client is not None:
            with suppress(Exception):
                client.close()
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True,
                         help="Emulator binary to boot (SDL2 or SDL3 build)")
    parser.add_argument("--backend", choices=("sdl2", "sdl3"), required=True,
                         help="Declared SDL major version this binary links -- the receipt "
                              "records this but also independently checks otool -L, so a "
                              "mislabeled binary cannot silently satisfy the SDL2 criteria")
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--mute-hold-seconds", type=float, default=5.0)
    parser.add_argument("--boot-timeout", type=float, default=120.0)
    parser.add_argument("--slot", type=int, default=int(os.environ.get("NS_E2E_SLOT", "3")))
    args = parser.parse_args(argv)

    # Resolve to absolute: SlotRunner shells out to `sheep boot`, which runs
    # with a different cwd, so a relative --artifact-dir would make SDL2's
    # disk audio driver (SDL_AUDIO_DISK_OUTPUT_FILE) and NS_UI_DUMP_DIR
    # silently miss the intended path instead of failing on the real defect.
    args.artifact_dir = args.artifact_dir.resolve()
    args.binary = args.binary.resolve()
    if args.artifact_dir.exists() and (
            not args.artifact_dir.is_dir() or any(args.artifact_dir.iterdir())):
        # Do not overwrite a prior result/refusal or let old UI evidence look
        # like this invocation. Refusal leaves the existing packet untouched.
        print(f"FATAL-HARNESS: artifact directory is not empty: {args.artifact_dir}")
        return 4
    args.artifact_dir.mkdir(parents=True, exist_ok=True)

    reason = preflight_assets()
    if reason:
        receipt = {"schema_version": 1, "verdict": "UNMEASURED", "reason": reason,
                    "backend": args.backend}
        (args.artifact_dir / "result.json").write_text(json.dumps(receipt, indent=2) + "\n")
        print(f"UNMEASURED: {reason}")
        return 4

    if not args.binary.is_file():
        receipt = {"schema_version": 1, "verdict": "UNMEASURED",
                    "reason": f"binary not found: {args.binary}", "backend": args.backend}
        (args.artifact_dir / "result.json").write_text(json.dumps(receipt, indent=2) + "\n")
        print(f"UNMEASURED: binary not found: {args.binary}")
        return 4

    otool = subprocess.run(["otool", "-L", str(args.binary)], capture_output=True, text=True)
    linked_sdl = [line.strip() for line in otool.stdout.splitlines() if "SDL" in line]
    sdl_major_confirmed = None
    for line in linked_sdl:
        if "libSDL3" in line:
            sdl_major_confirmed = "sdl3"
        elif "libSDL2" in line:
            sdl_major_confirmed = "sdl2"
    if sdl_major_confirmed != args.backend:
        print(f"FAIL: --backend {args.backend} does not match linked SDL identity: {linked_sdl}")
        return 1

    result = run_backend(args.binary, args.backend, args.artifact_dir,
                          args.mute_hold_seconds, args.slot, args.boot_timeout)
    result["linked_sdl"] = linked_sdl
    result["binary_sha256"] = file_sha256(args.binary)
    result["git_revision"] = git_revision()
    if args.backend == "sdl3" and result.get("verdict") == "PASS":
        result["verdict"] = "PASS (control only -- cannot satisfy any SDL2 criterion)"
    (args.artifact_dir / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    print(json.dumps(result, indent=2, default=str))
    if result.get("verdict") == "FATAL-HARNESS":
        return 4
    return 0 if str(result.get("verdict", "")).startswith("PASS") else 1


if __name__ == "__main__":
    sys.exit(main())
