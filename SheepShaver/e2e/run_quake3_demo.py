#!/usr/bin/env python3
"""Run the classic Mac Quake III Arena demo on a private games disk clone."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import secrets
import signal
import statistics
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops, ImageOps

from run_ati_video import PROFILE, wait_for_desktop
from sse2e import failure_bundle, fast_path, finder, guards, native_nvram, newworld, observe, ocr, vm_policy, waits
from sse2e.driver import UiDriver
from sse2e.session import GuestSession, file_sha256

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"


def _load_exact_lease_identity():
    script = TOOLS_DIR / "guest-file-mapping-probe" / "run_acceptance.py"
    spec = importlib.util.spec_from_file_location("_gfm_acceptance_q3", script)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load exact_lease_identity from {script}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod.exact_lease_identity


EXACT_LEASE_IDENTITY = _load_exact_lease_identity()


def _verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict:
    emu_pid, start_token = EXACT_LEASE_IDENTITY(run_dir)
    start_ts = int(start_token.split(":", 1)[0])
    if start_ts < start_floor:
        raise RuntimeError(f"FATAL-HARNESS: stale lease start={start_ts} < floor={start_floor}")
    os.kill(emu_pid, 0)
    return {"emu_pid": emu_pid, "start_token": start_token, "rundir": str(run_dir)}


def _terminate_bound_lease_if_unclean(
    guest: object,
    exact_lease: dict | None,
    outcome: dict | None,
    start_floor: int,
) -> None:
    """Terminate only our own bound-lease wrapper/emulator pair on timeout or exception."""
    if outcome is not None and outcome.get("powerdown"):
        return
    lease_obj = getattr(guest, "lease_identity", None)
    run_dir_text = (
        exact_lease.get("rundir")
        if exact_lease and exact_lease.get("rundir")
        else getattr(lease_obj, "rundir_text", None)
        or (str(lease_obj.run_dir) if getattr(lease_obj, "run_dir", None) else None)
    )
    if not run_dir_text:
        return
    lease_file = Path(run_dir_text).parents[1] / "lease"
    if not lease_file.is_file():
        return
    lkv = newworld.key_value_file(lease_file)
    if lkv.get("rundir") != run_dir_text:
        return
    start_raw = lkv.get("start", "")
    if not start_raw.isdigit() or int(start_raw) < start_floor:
        return
    for key in ("emu_pid", "wrapper_pid"):
        raw_pid = lkv.get(key, "")
        if raw_pid.isdigit() and int(raw_pid) > 1:
            try:
                os.kill(int(raw_pid), signal.SIGTERM)
            except OSError:
                pass
    time.sleep(0.8)
    subprocess.run([str(TOOLS_DIR / "ss-reap.sh")], capture_output=True)


def _binary_build_id(binary_path: Path, launch_path: Path) -> str:
    if launch_path.is_file():
        kv = newworld.key_value_file(launch_path)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(TOOLS_DIR / "core" / "build-identity"), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    return proc.stdout.strip().split()[0]

TIMING = re.compile(
    r"\b(\d+)\s+frames[.,: ]+(\d+[.,]\d+)\s+seconds[.,: ]+(\d+[.,]\d+)\s+fps\b",
    re.I,
)
REJECTED = re.compile(r"^\[ATI-PRIM-REJECT\] reason=([\w-]+) count=([1-9]\d*)", re.M)
PRIMITIVES = re.compile(r"^\[ATI-PRIM-SINK\].*?\baccepted=(\d+)\b", re.M)
HOST_SWAP = re.compile(r"^\[OPENGL-SPIKE\] synchronous-window-swap=1 .*\bcount=(\d+)$", re.M)
HOST_SUMMARY = re.compile(
    r"^\[OPENGL-SPIKE\] summary swaps=(\d+) rejected=(\d+) swap-us=(\d+) "
    r"readback-us=(\d+) max-swap-us=(\d+) timed=1$", re.M,
)
HOST_WINDOW_TIMING = re.compile(
    r"^\[OPENGL-SPIKE\] window-timing count=(\d+) swap-us=(\d+) readback-us=(\d+)$", re.M,
)
DEMO001_FRAMES = 1346
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-ref-20261229.dsk")
STANDARD_DISPLAY_PROFILE = "newworld-native-product-v0228"
STANDARD_DISPLAY_ENV = dict.fromkeys((
    "NS_M18_DEV_ATI", "NS_M18_ATI_APERTURES", "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D", "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
    "NS_M18_RAGE128PS_FINDER_HOSTDATA", "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
), "0")
SHEEPSTATION_DISPLAY_ENV = {**STANDARD_DISPLAY_ENV, "NS_SHEEPSTATION_DISPLAY": "1"}
STANDARD_SCANOUT = re.compile(r"^\[M11-FB\] aperture mapped: .*\(NewSheep display, quiet\)$", re.M)
SHEEPSTATION_OF_WITNESS = re.compile(
    r"^\[SHEEPSTATION-DISPLAY\] authored OF identity on video@e: model=SheepStation,Display\b.*",
    re.M,
)


def wait_for_desktop_or_aaud(guard, timeout: float) -> bool:
    """Wait for settled Finder desktop, failing fast on the known pre-Finder VM-off 'aaud' spin."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            text = guard.read_text(guard.identity.run_dir / "boot.log")
            lines = text.splitlines()
            if any(
                line.startswith("[READY] desktop settled frontApp='Finder' ")
                and "modal=0" in line
                for line in lines
            ):
                return True
            if (
                "68kPC(r24)=22000407" in text
                and "61617564" in text
                and (
                    "[ALARM] boot stalled" in text
                    or "sampled 4 consecutive heartbeats" in text
                )
            ):
                raise RuntimeError(
                    "pre-Finder Apple Audio Extension ('aaud') spin at 68kPC=22000407"
                )
        except FileNotFoundError:
            pass
        time.sleep(2.0)
    return False


def timing_result(text: str, marker: str | None) -> dict | None:
    # The ATI route keeps the replay marker in the same OCR frame as the score.
    # The hosted route has already verified that the console was cleared.
    if marker is not None:
        _, present, text = text.lower().rpartition(marker)
        if not present:
            return None
    match = TIMING.search(text)
    if match is None:
        return None
    frames, seconds, fps = int(match[1]), float(match[2].replace(",", ".")), float(match[3].replace(",", "."))
    if frames <= 0 or seconds <= 0 or fps <= 0:
        return None
    # Quake prints one decimal place for seconds and FPS. Allow its rounding.
    if not frames / (seconds + 0.051) - 0.051 <= fps <= frames / max(seconds - 0.051, 0.001) + 0.051:
        return None
    return {"frames": frames, "seconds": seconds, "fps": fps}


def primitive_rejections(log: str) -> dict[str, int]:
    """Keep the last emitted lower bound for each GPU rejection reason."""
    counts = {}
    for reason, count in REJECTED.findall(log):
        counts[reason] = max(counts.get(reason, 0), int(count))
    return counts


def console_command(console, text: str) -> None:
    console.type_text(text, delay=0.045)
    console.key("return")


def read_console(console, frame: Path) -> str:
    console.capture(str(frame))
    with Image.open(frame) as captured:
        # The console occupies the top half of the 640x480 demo display.
        console_crop = captured.convert("L").crop((0, 0, captured.width, captured.height // 2))
        console_crop = ImageOps.invert(console_crop.point(lambda shade: 255 if shade >= 155 else 0))
        console_crop.resize((console_crop.width * 3, console_crop.height * 3), Image.Resampling.NEAREST).save(
            frame.with_suffix(".ocr.png")
        )
    return ocr.read(frame.with_suffix(".ocr.png"), psm=6, timeout=10)


def run_timedemo(console, artifacts: Path, count: int, timeout: float) -> list[dict]:
    results = []
    console.key("`")
    time.sleep(0.6)
    console_command(console, "timedemo 1")
    for index in range(count):
        marker = "qbench" + "".join(secrets.choice("23456789") for _ in range(6))
        # Playback closes the console. Quake executes nextdemo after printing the score.
        console_command(console, "set nextdemo toggleconsole")
        console_command(console, f"echo {marker}")
        console_command(console, "demo demo001")
        frame = artifacts / f"timedemo-{index + 1}.png"
        deadline = time.monotonic() + timeout
        result = None
        while time.monotonic() < deadline:
            time.sleep(2)
            text = read_console(console, frame)
            frame.with_suffix(".txt").write_text(text)
            result = timing_result(text, marker)
            if result is not None:
                break
        if result is None:
            raise ocr.OcrUnmeasured(f"could not confirm timedemo {index + 1} from its console receipt")
        results.append(result)
    console_command(console, "quit")
    return results


def read_host_score(console, frame: Path) -> dict | None:
    console.capture_region(str(frame), 0, 144, 340, 80)
    lines = []
    with Image.open(frame) as captured:
        console = captured.convert("L")
    for y in (48, 32, 16, 0, 64):
        band = console.crop((0, y, console.width, y + 17))
        variants = (ImageOps.autocontrast(band, cutoff=1), band.point(lambda shade: 255 if shade >= 110 else 0))
        for index, variant in enumerate(variants):
            ink = ImageOps.invert(variant)
            enlarged = ink.resize((ink.width * 3, ink.height * 3), Image.Resampling.BICUBIC)
            line = frame.with_suffix(f".line-{y}-{index}.png")
            ImageOps.expand(enlarged, border=12, fill=255).save(line)
            text = ocr.read(line, psm=7, timeout=5)
            lines.append(text)
            result = timing_result(text, None)
            if result is not None and result["frames"] == DEMO001_FRAMES:
                frame.with_suffix(".txt").write_text("\n".join(lines))
                return result
    frame.with_suffix(".txt").write_text("\n".join(lines))
    return None


def host_console_open(frame: Path) -> bool:
    # The demo console has a broad red backing, including behind the text.
    # After an OCR miss this distinguishes an open console from the arena.
    with Image.open(frame) as captured:
        red, green, blue = captured.convert("RGB").split()
    contrast = ImageChops.darker(ImageChops.subtract(red, green), ImageChops.subtract(red, blue))
    return sum(contrast.histogram()[8:]) >= contrast.width * contrast.height * 0.7


def console_ink(frame: Path) -> Image.Image:
    # Gray text has a green component, while the console background is red.
    with Image.open(frame) as captured:
        return captured.convert("RGB").getchannel("G").point(lambda shade: 255 if shade >= 40 else 0)


def console_echoed_token(ink: Image.Image) -> bool:
    # At 640x480, the 10-character token appears twice: after the six-character
    # echo prompt and space, then alone on the next line. Compare the glyphs
    # directly because OCR frequently confuses this font's narrow digits.
    command = ink.crop((64, 32, 144, 48))
    response = ink.crop((8, 48, 88, 64))
    return command.histogram()[255] >= 100 and not ImageChops.difference(command, response).getbbox()


def scene_content_tiles(frame: Path) -> int:
    # A black framebuffer with a visible HUD can still contain bright pixels.
    # Require textured-looking luminance over several parts of the gameplay crop.
    with Image.open(frame) as captured:
        scene = captured.convert("L")
    count = 0
    for row in range(3):
        for column in range(4):
            tile = scene.crop((
                column * scene.width // 4, row * scene.height // 3,
                (column + 1) * scene.width // 4, (row + 1) * scene.height // 3,
            ))
            histogram = tile.histogram()[24:]
            if sum(histogram) >= tile.width * tile.height * 0.04 and sum(bool(n) for n in histogram) >= 24:
                count += 1
    return count


def host_swaps(log: str) -> int:
    return max((int(value) for value in HOST_SWAP.findall(log)), default=0)


def replay_swap_timing(log: str, before: int) -> dict | None:
    # Take the difference between cumulative counters well inside the replay.
    # This avoids startup, console input and menu swaps after Quake finishes.
    stable = []
    for row in HOST_WINDOW_TIMING.findall(log):
        count, swap_us, readback_us = map(int, row)
        if before + 128 <= count <= before + DEMO001_FRAMES - 128:
            stable.append((count, swap_us, readback_us))
    if len(stable) < 2:
        return None
    first, last = stable[0], stable[-1]
    return {"swaps": last[0] - first[0], "swap_us": last[1] - first[1], "readback_us": last[2] - first[2]}


def wait_host_swaps(log_fn, target: int, deadline: float) -> None:
    while time.monotonic() < deadline:
        log = log_fn()
        if host_swaps(log) >= target:
            return
        if "[OPENGL-SPIKE] selector=408 " in log:
            raise RuntimeError("Quake unloaded the OpenGL bridge before the replay completed")
        time.sleep(0.5)
    raise ocr.OcrUnmeasured(f"OpenGL did not reach swap {target} within the replay timeout")


def wait_rage128_launch(log_fn, app_name: str, deadline: float, *, poll: float = 0.5) -> None:
    """Wait until Rage 128 Quake III takes over the display after Finder dispatch_open.

    Fullscreen MacQuake3 enters DrawSprocket/OpenGL immediately and stops servicing
    WaitNextEvent UI snapshots, so finder.open_app() times out even while Quake III
    is actively rendering on screen.
    """
    target = app_name.removesuffix(".app").casefold()
    while time.monotonic() < deadline:
        log = log_fn()
        if observe.saw_guest_crash(log) or failure_bundle.analyze_dserr(log).status == "error":
            raise RuntimeError(f"guest crash or system error while launching {app_name!r}")
        saw_app = any(
            (ev := observe.parse_app(line)) is not None and ev.app.casefold() == target
            for line in log.splitlines()
        )
        saw_ati = "[ATI-MODE]" in log or "[ATI-TEX-SAMPLE]" in log
        if saw_app and saw_ati:
            return
        time.sleep(poll)
    raise RuntimeError(f"timed out waiting for {app_name!r} Rage 128 launch witness")


def run_host_timedemo(console, guest, artifacts: Path, count: int, timeout: float, log_offset: int) -> list[dict]:
    def game_log():
        return guest.log_text()[log_offset:]

    # Let the startup animation play through the first attract scene. Opening
    # the console sooner reached a working prompt but Quake crashed on replay.
    wait_host_swaps(game_log, 1024, time.monotonic() + 75)
    console.key("esc")
    time.sleep(0.8)
    console.key("`")
    time.sleep(0.8)
    results = []
    for index in range(count):
        marker = "".join(secrets.choice("27") for _ in range(10))
        console_command(console, "clear")
        clear_frame = artifacts / f"timedemo-{index + 1}-clear.png"
        console.capture_region(str(clear_frame), 0, 144, 340, 80)
        if console_ink(clear_frame).crop((0, 0, 340, 64)).getbbox():
            raise ocr.OcrUnmeasured("could not verify that Quake cleared the console before replay")
        console_command(console, f"echo {marker}")
        marker_frame = artifacts / f"timedemo-{index + 1}-marker.png"
        for attempt in range(5):
            console.capture_region(str(marker_frame), 0, 144, 340, 80)
            if console_echoed_token(console_ink(marker_frame)):
                break
            if attempt == 4:
                raise ocr.OcrUnmeasured("could not verify that Quake echoed the current replay marker")
            time.sleep(0.6)
        console_command(console, "timedemo 1")
        time.sleep(0.8)
        console_command(console, "set nextdemo toggleconsole")
        time.sleep(0.8)
        console.type_text("demo demo001", delay=0.045)
        before = host_swaps(game_log())
        console.key("return")
        print(f"Quake III replay {index + 1} started after hosted swap {before}", flush=True)
        deadline = time.monotonic() + timeout
        # The host publishes the swap counter every 32 frames. Wait beyond
        # one complete demo before opening the console over the rendered scene.
        wait_host_swaps(game_log, before + DEMO001_FRAMES // 2, deadline)
        scene_frame = artifacts / f"timedemo-{index + 1}-scene.png"
        console.capture_region(str(scene_frame), 32, 24, 576, 406)
        wait_host_swaps(game_log, before + DEMO001_FRAMES + 96, deadline)
        frame = artifacts / f"timedemo-{index + 1}.png"
        result = None
        next_toggle = 0.0
        while result is None and time.monotonic() < deadline:
            result = read_host_score(console, frame)
            if result is not None:
                break
            now = time.monotonic()
            if now >= next_toggle and not host_console_open(frame):
                console.key("`")
                next_toggle = now + 3
            time.sleep(0.8)
        if result is None or result["frames"] != DEMO001_FRAMES:
            raise ocr.OcrUnmeasured(f"could not confirm timedemo {index + 1} after the current replay")
        result["scene_content_tiles"] = scene_content_tiles(scene_frame)
        swap_timing = replay_swap_timing(game_log(), before)
        if swap_timing is not None:
            result["middle_replay_swaps"] = swap_timing
        results.append(result)
    console_command(console, "quit")
    return results


def run(args, artifacts: Path, report: dict) -> int:
    private_disk = artifacts / "system.dsk"
    native = native_nvram.launch_inputs(args.native_nvram)
    extra_env = {
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "1" if args.guest_vm == "off" else "0",
    }
    host_opengl = args.renderer == "host-opengl"
    if args.display == "sheepstation":
        extra_env.update(SHEEPSTATION_DISPLAY_ENV)
    elif args.display == "standard":
        extra_env.update(STANDARD_DISPLAY_ENV)
    else:
        extra_env.update(NS_M18_RAGE128PS_3D_BACKEND="metal", NS_M18_RAGE128PS_TOPOLOGY_EXPAND="1")
    if host_opengl:
        extra_env.update(NS_OPENGL_SPIKE="1", NS_OPENGL_SPIKE_TIMINGS="1")
    start_floor = int(time.time()) - 2
    with GuestSession(
        args.system, artifacts / "ui", profile=report["profile"], clone_dest=private_disk,
        extra_env=extra_env, foreground_qualified=True, console_transport=args.console_transport,
        # Both shared and exclusive boots record timedemo results.
        finder_shadow=False,
        emulator_args=("--ether", "slirp") if host_opengl else (),
        admission_mode="exclusive" if args.benchmark else "shared", native=native,
        timeout=int(420 + args.runs * args.demo_timeout), measured=args.benchmark,
    ) as guest:
        try:
            report["console_transport"] = guest.console_transport
            report["lease"] = guest.lease_identity.to_dict()
            report["exact_lease_identity"] = _verify_live_exact_lease(
                Path(guest.lease_identity.rundir_text), start_floor
            )
            binary_path = Path(guest.lease_identity.binary)
            report["binary_sha256"] = file_sha256(binary_path)
            if not wait_for_desktop_or_aaud(guest.guard, 240):
                raise ocr.OcrUnmeasured("Finder desktop readiness was not observed")
            console = guest.attach_console()
            driver = UiDriver(
                session=guest, console=console, snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir, artifacts_dir=artifacts,
                guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
            )
            report["workload_log_offset"] = len(guest.log_text())
            if host_opengl:
                finder.open_path(
                    driver, (args.volume, *args.folder),
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    focus_desktop=True, timeout=25,
                )
                # Fullscreen Quake can keep Finder's last window in UI snapshots.
                # The hosted swaps are the launch witness after the Finder command.
                report["workload_log_offset"] = finder.dispatch_open(
                    driver, args.app, parent_title=(args.folder[-1] if args.folder else args.volume),
                    select_settle=0.6, cursor=lambda: len(guest.log_text()),
                )
                report["samples"] = run_host_timedemo(
                    console, guest, artifacts, args.runs, args.demo_timeout, report["workload_log_offset"],
                )
            else:
                finder.open_path(
                    driver, (args.volume, *args.folder),
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    focus_desktop=True, timeout=25,
                )
                # Fullscreen Quake stops pumping WaitNextEvent snapshots once ATI 3D takes over.
                report["workload_log_offset"] = finder.dispatch_open(
                    driver, args.app, parent_title=(args.folder[-1] if args.folder else args.volume),
                    select_settle=0.6, cursor=lambda: len(guest.log_text()),
                )
                wait_rage128_launch(
                    lambda: guest.log_text()[report["workload_log_offset"]:],
                    args.app,
                    time.monotonic() + 70,
                )
                time.sleep(3)
                report["samples"] = run_timedemo(console, artifacts, args.runs, args.demo_timeout)
            driver.wait_for(finder.is_finder_owner, step="quake3_return_to_finder", timeout=30)
            report["shutdown"] = guest.shutdown(timeout=60)
        finally:
            guest.runner.copy_artifacts(artifacts)
            _terminate_bound_lease_if_unclean(
                guest, report.get("exact_lease_identity"), report.get("shutdown"), start_floor
            )
    log = (artifacts / "boot.log").read_text()
    dserr = failure_bundle.analyze_dserr(log)
    report["dserr"] = dserr.to_dict()
    report["binary_build_id"] = _binary_build_id(binary_path, artifacts / "launch")
    if observe.saw_guest_crash(log) or dserr.status == "error":
        raise RuntimeError("guest crash or system error recorded")
    if (not observe.saw_clean_shutdown(log) or not report["shutdown"]["powerdown"]
            or report["shutdown"]["exit_code"] != 0):
        raise RuntimeError("guest did not shut down cleanly")
    if dserr.status != "clean":
        raise ocr.OcrUnmeasured("guest system-error state was unmeasured")
    nvram = native_nvram.witness(log, args.native_nvram)
    if not nvram["ok"]:
        raise ocr.OcrUnmeasured(nvram["reason"])
    if host_opengl:
        if args.display in ("standard", "sheepstation"):
            scanout = STANDARD_SCANOUT.search(log)
            if not scanout:
                raise ocr.OcrUnmeasured("the native display framebuffer was not confirmed")
            report["display_witness"] = scanout[0]
            of_identity = SHEEPSTATION_OF_WITNESS.search(log)
            if args.display == "sheepstation":
                if not of_identity:
                    raise ocr.OcrUnmeasured("SheepStation Display OF identity was not confirmed")
                report["of_identity_witness"] = of_identity[0]
            elif of_identity:
                raise RuntimeError("unexpected SheepStation Display OF identity on Standard Display")
        vm = vm_policy.read(log)
        report["guest_vm_witness"] = vm.to_dict()
        if args.guest_vm == "on" and not vm.vm_started:
            raise ocr.OcrUnmeasured("guest Virtual Memory did not report starting")
        if args.guest_vm == "off" and (vm.vm_started or vm.state != vm_policy.HYBRID):
            raise ocr.OcrUnmeasured("guest Virtual Memory off policy was not confirmed")
        summaries = HOST_SUMMARY.findall(log[report["workload_log_offset"]:])
        if not summaries or host_swaps(log) < DEMO001_FRAMES:
            raise ocr.OcrUnmeasured("the hosted OpenGL route has no complete swap receipt")
        swaps, rejected, swap_us, readback_us, peak_us = map(int, summaries[-1])
        report["host_opengl"] = {
            "swaps": swaps, "rejected": rejected, "swap_us": swap_us,
            "readback_us": readback_us, "max_swap_us": peak_us,
        }
        if rejected:
            raise RuntimeError("OpenGL rejected window swaps during the Quake III workload")
        # A recorded view in the darker arena contained five qualifying tiles.
        # Keep that view admissible while rejecting isolated bright HUD regions.
        for sample in report["samples"]:
            if sample["scene_content_tiles"] < 4:
                raise ocr.OcrUnmeasured(
                    f"the Quake scene crop showed content in only {sample['scene_content_tiles']} of 12 tiles"
                )
    else:
        receipt = PRIMITIVES.search(log)
        if receipt is None:
            raise ocr.OcrUnmeasured("ATI primitive sink receipt unavailable")
        report["ati_primitives_accepted"] = int(receipt[1])
        rejected = primitive_rejections(log[report["workload_log_offset"]:])
        if rejected:
            report["ati_primitive_rejection_lower_bounds"] = rejected
            raise RuntimeError("Rage 128 discarded 3D commands during the Quake III workload")
        if report["ati_primitives_accepted"] == 0:
            raise RuntimeError("no Rage 128 3D primitives accepted")
    frame_counts = {sample["frames"] for sample in report["samples"]}
    if len(frame_counts) != 1:
        raise ocr.OcrUnmeasured("timedemo frame counts disagree")
    report["median_fps"] = statistics.median(sample["fps"] for sample in report["samples"])
    report["verdict"] = "PASS"
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, default=DEFAULT_SYSTEM,
                        help="Prepared Quake III demo system disk (default: %(default)s)")
    parser.add_argument("--volume", default="untitled", help="Finder name of the system volume")
    parser.add_argument("--folder", action="append", help="Each folder under the volume, top-down (default: Quake 3 Demo)")
    parser.add_argument("--app", default="MacQuake3", help="Finder name of the installed demo")
    parser.add_argument("--renderer", choices=("rage128", "host-opengl"), default="rage128",
                        help="host-opengl requires a private disk with the SheepRazor 0.2.2 library installed")
    parser.add_argument("--display", choices=("rage128", "standard", "sheepstation"), default="rage128",
                        help="Select the guest display adapter for hosted OpenGL")
    parser.add_argument("--guest-vm", choices=("disk", "on", "off"), default="disk",
                        help="Hosted OpenGL VM policy. On requires the disk's saved VM setting to be on")
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--benchmark", action="store_true", help="Require an exclusive performance boot")
    parser.add_argument("--demo-timeout", type=float, default=120)
    parser.add_argument("--artifacts-dir", type=Path, help="Optional output directory for retained artifacts")
    parser.add_argument("--cleanup-clone", action="store_true",
                        help="Remove temporary system.dsk clone after recording result.json")
    parser.add_argument("--console-transport", choices=("shm", "rpc", "vnc"), default=None,
                        help="Override console transport (defaults to resolve_console_transport())")
    native_nvram.add_argument(parser, default="off")
    args = parser.parse_args()
    if not args.system.is_file() or args.runs < 1 or not 0 < args.demo_timeout <= 600:
        parser.error("--system must exist, --runs must be positive, and --demo-timeout must be in (0, 600]")
    if args.renderer != "host-opengl" and args.guest_vm != "disk":
        parser.error("--guest-vm on/off applies to --renderer host-opengl")
    if args.renderer != "host-opengl" and args.display in ("standard", "sheepstation"):
        parser.error("--display standard/sheepstation requires --renderer host-opengl")
    args.system = args.system.resolve()
    if args.folder is None:
        args.folder = ["Quake 3 Demo"]
    if args.artifacts_dir is not None:
        artifacts = args.artifacts_dir.resolve()
        artifacts.mkdir(parents=True, exist_ok=True)
    else:
        artifacts = Path(tempfile.mkdtemp(prefix="sheep-quake3-")).resolve()
    if args.native_nvram == "on" and not native_nvram.wrapped():
        try:
            code = native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), artifacts)
            return 4 if native_nvram.refused(code) else code
        except native_nvram.Unavailable as exc:
            print(f"UNMEASURED: {exc}")
            return 4
    print(f"Quake III artifacts: {artifacts}", flush=True)
    report = {
        "system": str(args.system),
        "profile": STANDARD_DISPLAY_PROFILE if args.display in ("standard", "sheepstation") else PROFILE,
        "display": args.display, "native_nvram": args.native_nvram,
        "disk_size": args.system.stat().st_size, "disk_mtime_ns": args.system.stat().st_mtime_ns,
        "app_path": [args.volume, *args.folder, args.app],
        "replay": "demo001", "renderer": args.renderer, "guest_vm": args.guest_vm,
        "exclusive_timing": args.benchmark, "load_before": os.getloadavg(), "verdict": "UNMEASURED",
    }
    code = 4
    try:
        code = run(args, artifacts, report)
    except ocr.OcrUnmeasured as exc:
        boot_log = artifacts / "boot.log"
        log = boot_log.read_text() if boot_log.is_file() else ""
        if observe.saw_guest_crash(log) or failure_bundle.analyze_dserr(log).status == "error":
            report.update(verdict="FAIL", reason="guest crash or system error recorded")
            code = 1
        elif args.renderer == "rage128" and (
            rejected := primitive_rejections(log[report.get("workload_log_offset", len(log)):])
        ):
            report.update(
                verdict="FAIL", reason="Rage 128 discarded 3D commands during the Quake III workload",
                ati_primitive_rejection_lower_bounds=rejected, timing_status=str(exc),
            )
            code = 1
        else:
            report.update(verdict="INCONCLUSIVE", reason=str(exc))
    except native_nvram.Unavailable as exc:
        report["reason"] = str(exc)
    except (OSError, RuntimeError) as exc:
        report.update(verdict="FAIL", reason=str(exc))
        code = 1
    finally:
        if args.cleanup_clone and (artifacts / "system.dsk").is_file():
            (artifacts / "system.dsk").unlink()
        boot_log = artifacts / "boot.log"
        if boot_log.is_file():
            report.update(fast_path.receipts(boot_log.read_text(), runner="quake3-demo"))
        report["load_after"] = os.getloadavg()
        (artifacts / "result.json").write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(report, indent=2))
    return code


if __name__ == "__main__":
    raise SystemExit(main())
