#!/usr/bin/env python3
"""#2087: does guest sound reach the host on the supported Mac OS 9.2.2 arm?

One boot of the `make e2e` lifecycle (profile newworld-e2e-v0228: universal 9.2.2 installer
medium, its own v02.28 ROM, the default guest VM policy of #3451), with guest sound switched on and
SDL's `disk` audio driver capturing the exact PCM the host device would have played. The host
speakers stay silent, so this lane is safe to run unattended.

The stimulus is the guest's own Alert Manager sound. `make e2e` ends by pressing the ADB Power
key, and Mac OS 9 answers with the Shut Down alert, whose stage-1 sound is the System alert
sound (Simple Beep: 22,050 Hz mono, 5,095 frames, #2560). That is played by the guest's native
AWACS sound component, which NewSheep patches to queue the samples to SDL. The run sets
NS_QUIET_SHUTDOWN=0 so the #2561 host-only quiet does not silence that beep.

Two independent instruments must agree before this scores PASS:
  * the emulator's [AUDIO-OUT] receipt (NS_AUDIO_OUT_RECEIPT=1, audio_sdl3.cpp), which counts
    non-silent frames in the final mixed buffer handed to SDL, per producer; and
  * the captured PCM file, which counts frames with any non-zero sample (byte-order free).

What this does NOT measure:
  * a startup chime. Neither the emulator nor the guest plays one on this arm: a real Power Mac's
    bong comes from its hardware boot ROM, which NewSheep does not run. SheepStation plays its own
    optional host-side chime with /usr/bin/afplay, outside this process (#2087);
  * CoreAudio itself (routing, the host's volume or mute): the disk driver stands in for it;
  * other guest sound paths: the Sound control panel, applications, the HLE Sound Manager pump.

Verdicts: PASS (0), FAIL (1), UNMEASURED (4, the stimulus or an instrument was missing), and
FATAL-HARNESS (4, this harness could not prove which run it read). A lifecycle failure of the
underlying boot keeps that runner's nonzero exit code and scores audio UNMEASURED.
"""
from __future__ import annotations

import argparse
import array
import json
import os
import re
import subprocess
import sys
import time
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
# #2851 New Classic census: NS_E2E_CENSUS_PROFILE swaps the product profile for an
# explicitly named profile (e.g. newclassic-*) so the same runner can score New Classic. Unset (the
# default, and every product/gate run) leaves PROFILE byte-identical. It does NOT make the
# runner's product-only witnesses ([VM-STATE] policy, GMAC, cutover) apply to newclassic;
# a failure on those is a contract mismatch, not a guest result.
PROFILE = os.environ.get("NS_E2E_CENSUS_PROFILE") or PROFILE
READY_MARK = "[READY] desktop settled"
POWER_MARK = "[BOOT] host shutdown requested"
DISK_DRIVER_MARK = "Using SDL/disk audio output"
AUDIO_FORMAT_RE = re.compile(r"^Audio: (?P<rate>\d+) Hz, (?P<bits>\d+)-bit, (?P<channels>\d+) ch")
BURST_RE = re.compile(
    r"^\[AUDIO-OUT\] burst=(?P<n>\d+) start_ms=(?P<start>\d+) end_ms=(?P<end>\d+) "
    r"src_frames=(?P<src>\d+) out_frames=(?P<out>\d+) peak=(?P<peak>\d+) "
    r"sources=(?P<sources>\S*) audible=(?P<audible>[01])")
EXIT_RE = re.compile(r"^\[AUDIO-OUT\] when=exit (?P<body>.*)$")

EXIT_PASS, EXIT_FAIL, EXIT_UNMEASURED = 0, 1, 4


def parse_kv(text: str) -> dict[str, str]:
    return dict(part.split("=", 1) for part in text.split() if "=" in part)


def pcm_nonzero_frames(path: Path, channels: int, bits: int) -> int:
    """Frames with any non-zero sample. Byte-order free on purpose: SDL3's disk driver writes
    the device format, which is little-endian on arm64 even though the emulator mixes S16BE
    (measured 2026-10-22, #2087), and a zero sample is zero in either order. 16-bit only:
    8-bit silence is 0x80, so a zero count would not mean silence there."""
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
        return sum(1 for i in range(0, len(data), frame_bytes)
                   if any(data[i:i + frame_bytes]))
    words.frombytes(data)
    return len(words) - words.count(0)


def score(log_text: str, pcm_nonzero: int | None) -> dict:
    """Score one boot.log plus its PCM count. Pure, so the offline tests can pin each row."""
    lines = log_text.splitlines()
    result: dict = {"verdict": "UNMEASURED", "reasons": []}

    def first_index(mark: str) -> int | None:
        return next((i for i, line in enumerate(lines) if line.startswith(mark)), None)

    exit_lines = [EXIT_RE.match(line) for line in lines]
    exit_lines = [m for m in exit_lines if m]
    if not exit_lines:
        result["reasons"].append("no [AUDIO-OUT] when=exit receipt: binary predates the receipt, "
                                 "NS_AUDIO_OUT_RECEIPT was not armed, or the process died before exit")
        return result
    summary = parse_kv(exit_lines[-1]["body"])
    result["receipt"] = summary
    if summary.get("device_open") != "1":
        result["reasons"].append("audio device never opened (device_open!=1): sound was off")
        return result
    if first_index(DISK_DRIVER_MARK) is None:
        result["reasons"].append("SDL did not use the disk driver, so no PCM oracle exists")
        return result
    fmt = next((AUDIO_FORMAT_RE.match(line) for line in lines if AUDIO_FORMAT_RE.match(line)), None)
    result["format"] = fmt.groupdict() if fmt else None

    ready = first_index(READY_MARK)
    power = first_index(POWER_MARK)
    bursts = []
    for i, line in enumerate(lines):
        m = BURST_RE.match(line)
        if m:
            b = {k: (v if k == "sources" else int(v)) for k, v in m.groupdict().items()}
            b["line"] = i + 1
            b["phase"] = ("pre-ready" if ready is None or i < ready else
                          "finder" if power is None or i < power else "shutdown-alert")
            bursts.append(b)
    result["bursts"] = bursts
    result["pre_ready_bursts"] = sum(1 for b in bursts if b["phase"] == "pre-ready")
    result["pcm_nonzero_frames"] = pcm_nonzero

    if ready is None or power is None:
        result["reasons"].append("the boot never reached Finder and the Power-key request, so the "
                                 "shutdown alert sound was never requested")
        return result
    alert = [b for b in bursts if b["phase"] == "shutdown-alert" and "native" in b["sources"]]
    if pcm_nonzero is None:
        result["reasons"].append("PCM capture missing or unreadable: the oracle is absent")
        return result
    out_nonsilent = int(summary.get("out_nonsilent", "0"))
    if not alert:
        result["verdict"] = "FAIL"
        result["reasons"].append("the guest produced no native sound after the Power-key request "
                                 "(expected the Shut Down alert's System alert sound)")
    elif not any(b["audible"] for b in alert):
        result["verdict"] = "FAIL"
        result["reasons"].append("the guest played the alert sound but the host mix was silent "
                                 "(audible=0: mute, zero volume or host quiet)")
    elif pcm_nonzero == 0 or pcm_nonzero < out_nonsilent:
        # Every frame the receipt calls non-silent is non-zero, so the file can only hold more.
        result["verdict"] = "FAIL"
        result["reasons"].append(f"instruments disagree: receipt out_nonsilent={out_nonsilent} "
                                 f"but the PCM file has {pcm_nonzero} non-zero frames")
    else:
        result["verdict"] = "PASS"
        best = max(alert, key=lambda b: b["out"])
        result["reasons"].append(f"shutdown alert sound reached the host: {best['out']} non-silent "
                                 f"frames, peak {best['peak']}; PCM file {pcm_nonzero} non-zero frames")
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--artifact-dir", type=Path,
                        help="new or empty directory (default: artifacts/audio-922-<time>)")
    parser.add_argument("--binary", type=Path, help="passed through to run_newworld.py")
    # run_newworld.py owns the device: it wraps itself under the shared creator and scores
    # the native witnesses, so a lifecycle PASS here already includes the requested arm.
    parser.add_argument("--native-nvram", choices=("on", "off"), default="on",
                        help="boot with a fresh private native NVRAM device (default: on)")
    args = parser.parse_args(argv)

    out = (args.artifact_dir or HERE / "artifacts" / time.strftime("audio-922-%Y%m%d-%H%M%S")).resolve()
    if out.exists() and any(out.iterdir()):
        print(f"AUDIO-922-VERDICT: FATAL-HARNESS refusing non-empty artifact dir {out}")
        return EXIT_UNMEASURED
    out.mkdir(parents=True, exist_ok=True)
    # The token: a path no other run can have used. It must come back in THIS run's own slot
    # launch record (timing.json launch_env), which is what binds the boot.log we score.
    token = uuid.uuid4().hex
    pcm = out / f"capture-{token}.pcm"
    nw_dir = out / "newworld"
    if " " in str(pcm):
        print(f"AUDIO-922-VERDICT: FATAL-HARNESS path contains a space (env overlays cannot): {pcm}")
        return EXIT_UNMEASURED
    command = [sys.executable, str(HERE / "run_newworld.py"), "--profile", PROFILE, "--runs", "1",
               "--artifact-dir", str(nw_dir), "--pref", "nosound=false",
               "--env", "SDL_AUDIODRIVER=disk", "--env", f"SDL_AUDIO_DISK_OUTPUT_FILE={pcm}",
               "--env", "NS_AUDIO_OUT_RECEIPT=1", "--env", "NS_QUIET_SHUTDOWN=0",
               "--native-nvram", args.native_nvram]
    if args.binary:
        command += ["--binary", str(args.binary)]
    print("audio-922: " + " ".join(command), flush=True)
    # PK-14: the census override already chose PROFILE above; the child's release baseline
    # refuses ambient NS_E2E_* controls, so it must not inherit the variable.
    child_env = {k: v for k, v in os.environ.items() if k != "NS_E2E_CENSUS_PROFILE"}
    lifecycle_rc = subprocess.run(command, env=child_env).returncode

    def finish(verdict: str, rc: int, record: dict) -> int:
        record.setdefault("native_nvram", native)
        # #3672: the child's window state (hidden by NS_E2E_HIDE_WINDOW=1, or default), so a
        # hidden run is visible in this top-level verdict file too; None = timing unread.
        record.setdefault("window", window)
        record.update({"verdict": verdict, "lifecycle_rc": lifecycle_rc, "profile": PROFILE,
                       "token": token, "pcm": str(pcm), "command": command})
        (out / "audio-922.json").write_text(json.dumps(record, indent=2) + "\n")
        print(f"AUDIO-922-VERDICT: {verdict} " + "; ".join(record.get("reasons", [])))
        print(f"audio-922: evidence {out / 'audio-922.json'}")
        return rc

    timing_path = nw_dir / "timing.json"
    native: dict | None = None
    window: str | None = None
    try:
        timing = json.loads(timing_path.read_text())
    except (OSError, ValueError) as exc:
        return finish("FATAL-HARNESS", lifecycle_rc or EXIT_UNMEASURED,
                      {"reasons": [f"no readable {timing_path}: {exc}"]})
    window = timing.get("window")
    lease = timing.get("lifecycle_lease") or {}
    native = timing.get("native_nvram")
    if (native or {}).get("mode") != args.native_nvram:
        return finish("FATAL-HARNESS", lifecycle_rc or EXIT_UNMEASURED,
                      {"reasons": [f"the scored run's native NVRAM arm {native!r} is not the "
                                   f"requested --native-nvram {args.native_nvram}"]})
    if (f"SDL_AUDIO_DISK_OUTPUT_FILE={pcm}" not in str(timing.get("launch_env", ""))
            or not lease.get("rundir") or lease.get("rundir") != timing.get("run_dir")):
        return finish("FATAL-HARNESS", lifecycle_rc or EXIT_UNMEASURED,
                      {"reasons": ["the scored run's launch record does not carry this "
                                   "invocation's token, or its lease and run_dir disagree"]})
    if lifecycle_rc != 0 or timing.get("verdict") != "PASS":
        return finish("UNMEASURED", lifecycle_rc or EXIT_UNMEASURED,
                      {"reasons": [f"lifecycle did not pass (rc={lifecycle_rc}, "
                                   f"verdict={timing.get('verdict')}): audio not scored"]})
    log_text = (nw_dir / "boot.log").read_text(errors="replace")
    fmt = next((AUDIO_FORMAT_RE.match(line) for line in log_text.splitlines()
                if AUDIO_FORMAT_RE.match(line)), None)
    pcm_count = None
    if pcm.is_file() and fmt:
        try:
            pcm_count = pcm_nonzero_frames(pcm, int(fmt["channels"]), int(fmt["bits"]))
        except ValueError:
            pcm_count = None
    record = score(log_text, pcm_count)
    record["lifecycle_lease"] = lease
    rc = {"PASS": EXIT_PASS, "FAIL": EXIT_FAIL}.get(record["verdict"], EXIT_UNMEASURED)
    return finish(record["verdict"], rc, record)


if __name__ == "__main__":
    sys.exit(main())
