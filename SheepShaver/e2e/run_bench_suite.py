#!/usr/bin/env python3
"""Published Mac OS 9.2.2 benchmark workloads, driven the same way every time.

One entry point for the rows in docs/BENCHMARKS.md that had no tracked driver:

  startup      process launch -> Finder menu bar + Trash, then the Control Strip
  finder-copy  Cmd-D on the System Folder until the copy dialog closes
  speedometer  Speedometer 4.02 full suite (Cmd-A)
  macbench     MacBench 5.0 main tests at 800x600x32
  itunes       iTunes 2.0.4, 30 s AIFF -> 160 kbps MP3
  imovie       iMovie 2.0.1, 5 s NTSC DV -> CD-ROM Movie at 1024x768
  cinebench    CINEBENCH 2003 single-CPU render
  photoshop    Photoshop 7.0.1 Unsharp Mask (150%, 5 px, 0) on a 4096x4096 TIFF
  fractal      AltiVec Fractal Carbon 1.3 default render, vector counter on

run_photoshop_smoke.py and run_fractal_carbon_workload.py remain the correctness runners.

Every workload boots SheepStation Display, the default for new Macs. ``--display published`` boots
the profile and adapter behind the December 28 RC4 figures instead. The adapter the guest really got
is checked, recorded in result.json and part of the run directory's name.

A run is timing-qualified only with ``--measure``, which refuses to start unless it is under
``ns-host-lease exclusive``, waits on ns-loadgate and samples host load during the run. Without
it a run only proves the driver works: the result says ``timing: UNQUALIFIED``. So does a run with a
display setting from outside this file, or one that had to repeat a screen capture; ``unqualified``
in the result lists the reasons. Other ``--env`` settings, such as NS_JIT_*, stay measurable.

Scores are read from the screenshot by a person (or a separate parser): 7-9 px Geneva defeats
OCR digit by digit, so this runner never prints an OCR guess as a score. OCR only checks which
screen is showing; a reading that does not match raises OcrUnmeasured and scores INCONCLUSIVE.
"""
from __future__ import annotations

import argparse
import contextlib
import ctypes
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable, Iterator

HERE = Path(__file__).resolve().parent
TOOLS_DIR = HERE.parent / "tools"
for _p in (str(HERE), str(TOOLS_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from PIL import Image, ImageChops  # noqa: E402

import run_fractal_carbon_workload as fractal  # noqa: E402
import run_cinebench_ab as desktop  # noqa: E402  (640x480 desktop detectors)
from sse2e import app_runner, console_frame, failure_bundle, fast_path, finder, hfs_extract  # noqa: E402
from sse2e import journey, ocr, rpc, session, uidump, vm_policy  # noqa: E402

PROFILE = "newworld-native-product-v0228"
STANDARD_PROFILE = "newworld-e2e-v0228"     # no ATI devices
LOADGATE = TOOLS_DIR / "diagnostics" / "ns-loadgate.sh"
MAX_LOAD5 = 4.0
RPC_REPLY_TIMEOUT_S = 60.0

SYSTEM_VOLUME = "untitled"
CINEBENCH_VOLUME = "ClassicBench"
APPS_FOLDER = "Applications (Mac OS 9)"
MACBENCH_FOLDER = "MacBench\u00ae 5.0 \u0192"
MACBENCH_APP = "MacBench\u00ae 5.0"

# The fixture, encoder and preset are fixed, so a correct run reproduces these bytes exactly.
ITUNES_MP3 = "Fixture.mp3"
ITUNES_MP3_SHA256_PREFIX = "d8d3cbd0"
SYSTEM_FOLDER_ITEMS = 1855      # on disk-bench-clean
# Images every correct run paints. A stale or wrong screen fails instead of being scored.
IMAGE_SHA256_PREFIX = {
    "cinebench": "971cb0539557",
    "photoshop": "33f926086262",
    "fractal": "bcbc5cad5ee3",
}
IMOVIE_EXPORT = "Compare-CD.mov"
IMOVIE_EXPORT_SIZE = 396_520
IMOVIE_VIDEO_SHA256_PREFIX = "d1c755a6"

# MacBench main window at 800x600, relative to the screen. CD-ROM's fixed 1000 baseline shows
# whether the table is visible (the Graphics test draws over it); the other four are the scores.
MACBENCH_BASELINE = (248, 466, 289, 478)
MACBENCH_SCORES = {
    "processor": (248, 107, 289, 118),
    "disk": (248, 213, 289, 224),
    "graphics": (248, 333, 289, 344),
    "cdrom": (248, 453, 289, 464),
}


# Laid over PROFILE, whose own adapter is the ATI card, as the app does for a Mac set to that display.
STANDARD_DISPLAY_ENV = dict.fromkeys((
    "NS_M18_DEV_ATI", "NS_M18_ATI_APERTURES", "NS_M18_ATI_AGP_TOPOLOGY", "NS_M18_ATI_PM4_2D",
    "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY", "NS_M18_RAGE128PS_FINDER_HOSTDATA",
    "NS_EXPERIMENTAL_ATI_R100_IDENTITY"), "0")
DEFAULT_DISPLAY = "sheepstation"
DISPLAY_ENV = {
    "rage128": {},
    "standard": {**STANDARD_DISPLAY_ENV, "NS_SHEEPSTATION_DISPLAY": "0",
                 "NS_SHEEPSTATION_DISPLAY_ACCEL": "off"},
    "sheepstation": {**STANDARD_DISPLAY_ENV, "NS_SHEEPSTATION_DISPLAY": "1",
                     "NS_SHEEPSTATION_DISPLAY_ACCEL": "on"},     # the default for new Macs
}
# (profile, adapter) of the December 28 RC4 figures, which predate the SheepStation Display default.
PUBLISHED = {"imovie": (STANDARD_PROFILE, "standard"), "fractal": (STANDARD_PROFILE, "standard")}
PUBLISHED_REST = (PROFILE, "rage128")
# One word of the name of every NS_* setting that changes the adapter, its drawing or its presentation.
DISPLAY_SETTING = re.compile(
    r"_(DISPLAY|ATI|RAGE128(PS)?|R100|NDRV|FB|DM|GDM|GDEVICE|VBL|VIDEO|CURSOR|COPYBITS|OPENGL|SDL3?"
    r"|SILICONSHEEP|SEAMLESS|RESIZE)(?=_|$)")


def display_setup(workload: str, choice: str) -> tuple[str, str, dict[str, str]]:
    """The profile, the adapter that must boot, and the environment that selects it."""
    if choice == "published":
        return (*PUBLISHED.get(workload, PUBLISHED_REST), {})
    return PROFILE, choice, DISPLAY_ENV[choice]


def booted_display(log: str) -> str:
    """The adapter the guest really got: a refused request falls back without failing the boot."""
    if re.search(r"^\[SHEEPSTATION-DISPLAY\] authored OF identity .*\baccel=on\b", log, re.M):
        # Published but never armed means every drawing call stayed on the guest path.
        # A clean exit reports the counts; every arm undone means it fell back part way.
        armed = re.search(r"^\[SHEEPSTATION-QD2D\] ndrv_armed ", log, re.M)
        undone = re.search(r"^\[SHEEPSTATION-QD2D\] summary .*\barms=(\d+) disarms=(\d+)", log, re.M)
        if not armed or (undone and int(undone[2]) >= int(undone[1])):
            return "sheepstation-unarmed"
        # Any other value sends drawing calls back to the guest on purpose.
        if not re.search(r"^\[SHEEPSTATION-QD2D\] ndrv_armed .*\bfallback_test=off\b", log, re.M):
            return "sheepstation-fallback"
        return "sheepstation"
    if re.search(r"^\[M11-FB\] aperture mapped: .*\(ATI shared", log, re.M):
        # An R100 maps the same aperture; only the published identity tells the cards apart.
        if re.search(r"^\[ATI-R100-SPIKE\] ", log, re.M):
            return "r100"
        if not re.search(r"^\[ATI-RAGE128PS-SPIKE\] identity only: ", log, re.M):
            return "ati-unknown"
        gates = re.search(r"^CONFIG-FP: gates=(\S*)", log, re.M)
        return "rage128" if gates and "ATI_PM4_2D" in gates[1].split(",") else "rage128-no-2d"
    if re.search(r"^\[M11-FB\] aperture mapped: .*\(NewSheep display", log, re.M):
        return "standard" if "[SHEEPSTATION-DISPLAY] authored" not in log else "sheepstation-off"
    return "unknown"


def check_display(result: dict[str, Any], log: str, wanted: str) -> None:
    """Record the adapter, and fail a run that asked for another one."""
    result["display"] = booted_display(log)
    if result["verdict"] == "PASS" and result["display"] != wanted:
        result.update(verdict="FAIL", exit_code=1,
                      error=f"asked for the {wanted} display, booted {result['display']}")


def outside_display_settings(suite: dict[str, str], extra: dict[str, str]) -> list[str]:
    """Display settings this run gets from ``--env`` or the caller's shell instead of ``suite``.

    The emulator inherits the shell's variables, but the launcher lays ``suite`` over them.
    """
    given = {k: v for k, v in os.environ.items() if k not in suite}
    given.update([session.treatment_from_environment() or ("", "")])     # laid over both
    given.update(extra)
    return sorted(k for k, v in given.items()
                  if k.startswith("NS_") and DISPLAY_SETTING.search(k) and suite.get(k) != v)


def _rgb(path: Path) -> Image.Image:
    with Image.open(path) as im:
        return im.convert("RGB")


def _same(a: Image.Image, b: Image.Image, box: tuple[int, int, int, int]) -> bool:
    return ImageChops.difference(a.crop(box), b.crop(box)).getbbox() is None


def macbench_finished(baseline: Image.Image, frame: Image.Image) -> bool:
    """True when the score table is visible and all four scores have replaced their blanks."""
    return _same(baseline, frame, MACBENCH_BASELINE) and all(
        not _same(baseline, frame, box) for box in MACBENCH_SCORES.values())


def emulator_cpu_seconds(ctx: journey.JourneyContext) -> float:
    pid = ctx.session.lease_identity.emulator_pid
    out = subprocess.run(["/bin/ps", "-o", "cputime=", "-p", str(pid)],
                         capture_output=True, text=True, check=True).stdout.strip()
    total = 0.0
    for part in out.replace("-", ":").split(":"):
        total = total * 60 + float(part)
    return total


def require_image(workload: str, sha256: str) -> None:
    if not sha256.startswith(IMAGE_SHA256_PREFIX[workload]):
        raise RuntimeError(f"{workload} painted {sha256}, not {IMAGE_SHA256_PREFIX[workload]}...")


def attach_rpc(ctx: journey.JourneyContext) -> str:
    """File-poll snapshots omit the foreground process that Finder navigation waits on.

    Reuses the console's client: session.attach_rpc() would close it under the console.
    """
    ctx.driver.use_rpc_snapshots()
    # A guest busy launching an application can take many seconds to answer. Giving up leaves that
    # reply in the stream, where it is taken for the answer to the next request.
    ctx.session._rpc_client._stream.settimeout(RPC_REPLY_TIMEOUT_S)
    return "rpc"


def capture(ctx: journey.JourneyContext, name: str) -> Path:
    path = ctx.artifacts_dir / name
    ctx.driver.capture_screen(path)
    return path


# --- Startup --------------------------------------------------------------------------------

class _BsdInfo(ctypes.Structure):
    """struct proc_bsdinfo from <sys/proc_info.h>; only the start time is read."""
    _fields_ = [("head", ctypes.c_uint32 * 12), ("comm", ctypes.c_char * 16),
                ("name", ctypes.c_char * 32), ("tail", ctypes.c_uint32 * 6),
                ("start_sec", ctypes.c_uint64), ("start_usec", ctypes.c_uint64)]


def process_start_epoch(pid: int) -> float:
    """Kernel start time of `pid`, so launcher overhead never leaks into startup time."""
    info = _BsdInfo()
    lib = ctypes.CDLL("/usr/lib/libproc.dylib", use_errno=True)
    got = lib.proc_pidinfo(pid, 3, ctypes.c_uint64(0), ctypes.byref(info), ctypes.sizeof(info))
    if got != ctypes.sizeof(info) or not info.start_sec:
        raise RuntimeError(f"proc_pidinfo({pid}) returned {got}")
    return info.start_sec + info.start_usec / 1e6


def run_startup(out: Path, disk: Path, disc: Path | None, extra: dict[str, Any],
                timeout: int) -> dict[str, Any]:
    """Boot once and time the first frames showing Finder, then the Control Strip.

    Each time is the END of its capture, so it is an upper bound by one poll (about 0.1 s).
    """
    result: dict[str, Any] = {"schema_version": 1, "verdict": "UNMEASURED", "exit_code": 4,
                              **extra}
    spec = build_spec("startup", disc, "", extra["env"], profile=extra["profile"])
    dump = out / "ui"
    dump.mkdir()
    with tempfile.TemporaryDirectory(prefix="ns-bench-startup-") as work:
        sess = session.GuestSession(
            disk, dump, profile=spec.profile, extra_env=spec.extra_env,
            emulator_args=spec.emulator_args, timeout=timeout,
            allow_exclusive_admission=True, clone_dest=Path(work) / "system.dsk", su_mode="off")
        try:
            pid = sess.start().emulator_pid
            start = process_start_epoch(pid)
            while True:     # a quiet host gets here before the emulator logs its RPC socket
                try:
                    console = sess.attach_console(timeout=15.0)
                    break
                except rpc.RpcError:
                    if time.time() - start > 10:
                        raise
                    time.sleep(0.05)
            marks: dict[str, float] = {}
            frame = out / "poll.png"
            while "control_strip_s" not in marks:
                if time.time() - start > 180:
                    raise RuntimeError(f"desktop not reached in 180 s: {marks}")
                console.capture(str(frame))
                now = round(time.time() - start, 3)
                image = _rgb(frame)
                if not (desktop.is_menubar_candidate(image) and desktop.is_trash_drawn(image)):
                    marks.pop("finder_s", None)     # a half-drawn frame is not the desktop
                    time.sleep(0.05)
                    continue
                if "finder_s" not in marks:
                    marks["finder_s"] = now
                    frame.replace(out / "01-finder.png")
                if desktop.is_control_strip_drawn(image):
                    marks["control_strip_s"] = now
                    marks["cpu_to_strip_s"] = desktop.proc_cpu_seconds(pid)
                    image.save(out / "02-control-strip.png")
            result["state"] = marks
            time.sleep(4.0)
            result["shutdown"] = sess.shutdown(timeout=90.0)
        except Exception as exc:    # the receipt below still has to be written
            result["error"] = f"{type(exc).__name__}: {exc}"
        finally:
            sess.close()
        log = ""
        with contextlib.suppress(Exception):
            log = sess.log_text()
        (out / "boot.log").write_text(log)
    dserr = failure_bundle.analyze_dserr(log)
    failures = vm_policy.policy_failures(log)
    result["bootLogReceipts"] = fast_path.receipts(log, runner="bench_suite")
    result["dserr"] = {"status": dserr.status, "codes": dserr.codes}
    shutdown = result.get("shutdown") or {}
    if "error" not in result:
        ok = (shutdown.get("exit_code") == 0 and shutdown.get("powerdown") is True
              and dserr.status == "clean" and not dserr.codes and not failures)
        result.update(verdict="PASS" if ok else "FAIL", exit_code=0 if ok else 1)
        if not ok:
            result["error"] = f"dserr={result['dserr']} vm={failures} shutdown={shutdown}"
    return result


# --- Finder duplicate -----------------------------------------------------------------------

# Desktop to the right of the volume window, which the 640x480 copy dialog overlaps.
COPY_DIALOG_EDGE = (426, 76, 460, 182)


def copy_dialog_open(before: Image.Image, frame: Image.Image) -> bool:
    return not _same(before, frame, COPY_DIALOG_EDGE)


def finder_copy_steps() -> tuple[journey.JourneyStep, ...]:
    def select(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_volume(SYSTEM_VOLUME, timeout=45.0)
        ctx.driver.type_text("System Folder", delay=0.06)
        ctx.sleep(1.0)
        capture(ctx, "01-selected.png")
        return "System Folder"

    def duplicate(ctx: journey.JourneyContext) -> str:
        # Host frames only: guest snapshots run on the guest CPU and slow the copy.
        before = _rgb(capture(ctx, "02-before.png"))
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.key("super-d")

        def wait_dialog(wanted: bool, name: str, timeout: float) -> None:
            deadline = ctx.clock() + timeout
            while copy_dialog_open(before, _rgb(capture(ctx, name))) is not wanted:
                if ctx.clock() > deadline:
                    raise RuntimeError(f"copy dialog open={wanted} not seen in {timeout:.0f} s")
                ctx.sleep(0.05)

        wait_dialog(True, "03-copying.png", 30.0)
        wait_dialog(False, "04-closed.png", 180.0)
        ctx.state["wall_s"] = round(ctx.clock() - t0, 3)
        ctx.state["cpu_s"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        ctx.sleep(1.5)
        capture(ctx, "05-done.png")
        return f"{ctx.state['wall_s']}s"

    return (journey.JourneyStep("select_system_folder", select),
            journey.JourneyStep("duplicate", duplicate))


@contextlib.contextmanager
def stopped_volume(clone: Path) -> Iterator[Any]:
    """Read-only catalog of a stopped private clone; nothing is mounted on the host."""
    sys.path.insert(0, str(TOOLS_DIR / "diagnostics"))
    import ns_hfs_disk_receipt as receipt
    reader = receipt.Reader(clone)
    try:
        yield receipt.select_volume(reader, receipt.parse_apm(reader))[1]
    finally:
        reader.close()


def export_one(pctx: app_runner.PostRunContext, name: str) -> tuple[Path, bytes]:
    """Copy the single guest file called `name` out of the stopped clone."""
    data = hfs_extract.extract_unique_data_file(pctx.clone_media, name)[1]
    path = pctx.artifacts / name
    path.write_bytes(data)
    return path, data


def verify_finder_copy(pctx: app_runner.PostRunContext) -> dict[str, Any]:
    """Count both folders in the stopped clone: a short copy must not score."""
    with stopped_volume(pctx.clone_media) as vol:
        paths = [str(i.get("path", "")) for i in vol.catalog_inventory()]
    # The Finder counts the folder itself, hence the + 1.
    counts = {name: 1 + sum(p.startswith(f"/{name}/") for p in paths)
              for name in ("System Folder", "System Folder copy")}
    failures = []
    if not counts["System Folder copy"] == counts["System Folder"] == SYSTEM_FOLDER_ITEMS:
        failures.append(f"duplicate is incomplete: {counts}")
    return {"fields": {"item_counts": counts}, "failures": failures}


# --- Speedometer ----------------------------------------------------------------------------

SPEEDOMETER_DIALOG = (200, 90, 440, 200)      # both dialogs sit here at 640x480


def speedometer_dialog(text: str) -> str | None:
    """Which dialog a host frame shows: the end of the suite, or a skipped-test alert."""
    text = text.lower()
    if "tests are done" in text:
        return "done"
    return "alert" if "will be skipped" in text else None


def wait_speedometer_dialog(ctx: journey.JourneyContext, name: str, timeout: float) -> str:
    """Host frames only: a guest snapshot during the suite takes time from the test it lands in."""
    deadline = ctx.clock() + timeout
    while ctx.clock() < deadline:
        frame = capture(ctx, name)
        dialog = speedometer_dialog(desktop.ocr_text(frame, crop=SPEEDOMETER_DIALOG, psm=6))
        if dialog:
            return dialog
        ctx.sleep(0.5)
    raise ocr.OcrUnmeasured(f"no Speedometer dialog was read in {timeout:.0f} s")


def _has_buttons(snap: uidump.Snapshot, *names: str) -> bool:
    front = snap.front_window()
    return front is not None and set(names) <= {i.text for i in front.items}


def wait_alert_gone(ctx: journey.JourneyContext, name: str, timeout: float = 5.0) -> None:
    """Outlast a stale frame: RC3 returns each capture one late, and a second Return meant for the
    old alert would land in the running tests or dismiss the final dialog unseen."""
    deadline = ctx.clock() + timeout
    while ctx.clock() < deadline:
        ctx.sleep(0.5)
        frame = capture(ctx, name)
        if speedometer_dialog(desktop.ocr_text(frame, crop=SPEEDOMETER_DIALOG, psm=6)) != "alert":
            return


def speedometer_steps(volume: str | None, passes: int = 1) -> tuple[journey.JourneyStep, ...]:
    def launch(ctx: journey.JourneyContext) -> str:
        if volume:
            ctx.finder.open_volume(volume, timeout=45.0)
            parent = volume
        else:
            ctx.finder.open_path([SYSTEM_VOLUME, "Benchmarks", "Speedometer 4.02"], timeout=45.0)
            parent = "Speedometer 4.02"
        # Not finder.open_app: the first window is an untitled splash dialog, which it (and the
        # default guards, here and below) treat as an unexpected alert.
        finder.dispatch_open(ctx.driver, "Speedometer", parent_title=parent,
                             select_settle=1.0, clear=False)
        ctx.driver.wait_for(lambda s: s.raw.get("frontApp") == "Speedometer 4.02",
                            step="speedometer_launch", timeout=45.0, enforce_guards=False)
        ctx.sleep(2.0)
        capture(ctx, "01-splash.png")
        ctx.driver.key("enter")     # winged-Mac splash
        ctx.sleep(2.0)
        ctx.driver.key("esc")       # shareware notice
        ctx.sleep(1.0)
        capture(ctx, "02-main.png")
        return "main"

    def run_suite(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-a")
        ctx.driver.wait_for(lambda s: _has_buttons(s, "Eject", "Desktop"), step="choose_disk",
                            timeout=20.0, enforce_guards=False)
        capture(ctx, "03-choose-disk.png")
        ctx.driver.key("super-d")   # Desktop lists all mounted volumes; pick untitled explicitly
        ctx.sleep(0.8)
        ctx.driver.type_text(SYSTEM_VOLUME, delay=0.06)
        ctx.sleep(0.6)
        capture(ctx, "04-disk-chosen.png")
        t0 = ctx.clock()
        ctx.driver.key("enter")
        for _ in range(4):      # an alert ("no monochrome graphics") stops the suite until OK
            if wait_speedometer_dialog(ctx, "04-progress.png", 180.0) == "done":
                break
            capture(ctx, "04-alert.png")
            ctx.driver.key("enter")
            wait_alert_gone(ctx, "04-progress.png")
        else:
            raise RuntimeError("Speedometer raised more alerts than expected")
        ctx.state["suite_wall_s"] = round(ctx.clock() - t0, 3)
        capture(ctx, "05-all-done.png")
        ctx.driver.key("enter")
        ctx.sleep(1.5)
        capture(ctx, "06-results.png")
        ctx.driver.vnc.click(480, 132)      # CPU/disk/math ratings are behind the Mix window
        ctx.sleep(1.0)
        capture(ctx, "07-performance.png")
        return f"{ctx.state['suite_wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.finder.quit_to_finder(app_name="Speedometer 4.02", save_policy="discard")
        return "finder"

    def keep(number: int) -> Any:
        def step(ctx: journey.JourneyContext) -> str:
            for shot in ("05-all-done", "06-results", "07-performance"):
                (ctx.artifacts_dir / f"{shot}.png").rename(
                    ctx.artifacts_dir / f"pass{number}-{shot}.png")
            ctx.state[f"pass{number}_wall_s"] = ctx.state["suite_wall_s"]
            return "kept"
        return step

    # The first pass includes translating the test code; later passes in the session do not.
    steps = [journey.JourneyStep("launch", launch), journey.JourneyStep("run_suite", run_suite)]
    for number in range(1, passes):
        steps += [journey.JourneyStep(f"keep_pass{number}", keep(number)),
                  journey.JourneyStep(f"run_suite{number + 1}", run_suite)]
    return (*steps, journey.JourneyStep("quit", quit_app))


# --- MacBench -------------------------------------------------------------------------------

def macbench_steps() -> tuple[journey.JourneyStep, ...]:
    def launch(ctx: journey.JourneyContext) -> str:
        screen = ctx.driver.snapshot().raw.get("screen")
        if screen != {"width": 800, "height": 600, "depth": 32}:
            raise RuntimeError(f"MacBench needs 800x600x32, guest reports {screen}")
        # The keyboard path cannot type the registered sign, so select by prefix.
        ctx.finder.open_path([SYSTEM_VOLUME], timeout=45.0)
        ctx.finder.open_folder(MACBENCH_FOLDER, parent_title=SYSTEM_VOLUME,
                               selection_name="MacBench", timeout=45.0)
        ctx.finder.open_app(MACBENCH_APP, parent_title=MACBENCH_FOLDER, selection_name="MacBench",
                            app_process_name=MACBENCH_APP, timeout=60.0,
                            close_to_desktop_first=False)
        ctx.sleep(3.0)
        ctx.state["ready_png"] = str(capture(ctx, "01-ready.png"))
        return "ready"

    def run_tests(ctx: journey.JourneyContext) -> str:
        front = ctx.driver.snapshot().front_window()
        if front is None or front.title != MACBENCH_APP:
            raise RuntimeError(f"MacBench window is not in front: {front!r}")
        box = front.content_bounds
        ctx.driver.click_when_converged(box.left + 55, box.top + 18)   # stopwatch
        ctx.sleep(2.0)
        capture(ctx, "02-long-test-warning.png")
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.key("enter")
        # No guest snapshots from here: the tests never yield, so one would time out and
        # perturb the score. The host framebuffer is enough to see the scores appear.
        baseline = _rgb(Path(ctx.state["ready_png"]))
        deadline, settled, last = t0 + 360.0, 0, None
        while ctx.clock() < deadline:
            ctx.sleep(3.0)
            frame = _rgb(capture(ctx, "03-progress.png"))
            if macbench_finished(baseline, frame):
                table = frame.crop((0, 95, 300, 585))
                settled = settled + 1 if last is not None and \
                    ImageChops.difference(table, last).getbbox() is None else 1
                last = table
                if settled == 2:
                    break
            else:
                settled, last = 0, None
        else:
            raise RuntimeError("MacBench did not finish its four main tests in 360 s")
        # Upper bound: includes the 3 s poll and one settle interval.
        ctx.state["suite_wall_s_max"] = round(ctx.clock() - t0, 3)
        ctx.state["suite_cpu_s"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        capture(ctx, "04-scores.png")
        return "done"

    def quit_app(ctx: journey.JourneyContext) -> str:
        box = ctx.driver.snapshot().front_window().content_bounds
        ctx.driver.key("super-q")
        ctx.sleep(2.0)
        capture(ctx, "05-quit.png")
        ctx.driver.vnc.click(267, 224)  # Don't Save: the alert publishes no items
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="macbench_quit",
                            timeout=30.0)
        return f"from {box.left},{box.top}"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("run_tests", run_tests),
            journey.JourneyStep("quit", quit_app))


# --- CINEBENCH ------------------------------------------------------------------------------

def cinebench_steps(from_disc: bool = False) -> tuple[journey.JourneyStep, ...]:
    """Stop querying at dispatch. A late launch snapshot can poison the next read."""
    def launch(ctx: journey.JourneyContext) -> str:
        if from_disc:
            desktop.launch_cinebench(ctx.driver)
        else:
            ctx.finder.open_path([SYSTEM_VOLUME, "Benchmarks", "CINEBENCH 2003"], timeout=45.0)
            finder.dispatch_open(ctx.driver, "CINEBENCH 2003", parent_title="CINEBENCH 2003",
                                 select_settle=1.0, clear=False)
        deadline = ctx.clock() + 60.0
        while ctx.clock() < deadline:
            text = desktop.ocr_text(capture(ctx, "01-main.png")).lower()
            if "rendering (1 cpu" in text or "start all tests" in text:
                ctx.sleep(1.5)
                return "ready"
            ctx.sleep(1.0)
        raise RuntimeError("CINEBENCH main window did not appear")

    def render(ctx: journey.JourneyContext) -> str:
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.vnc.click(*desktop.BTN_RENDER_1CPU)
        while ctx.clock() - t0 < 400.0:
            ctx.sleep(1.0)
            frame = capture(ctx, "02-progress.png")
            now = ctx.clock()
            text = desktop.ocr_text(frame, crop=desktop.SCORE_BOX, psm=7)
            if any(ch.isdigit() for ch in text) and "---" not in text:
                break
        else:
            raise RuntimeError("CINEBENCH printed no score in 400 s")
        # Upper bound by the 1 s poll, as in the published render times.
        ctx.state["wall_s"] = round(now - t0, 3)
        ctx.state["cpu_s"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        ctx.sleep(1.5)
        done = capture(ctx, "03-score.png")
        ctx.state["render_sha256"] = desktop.castle_digest_and_diff(done, None)[0]
        require_image("cinebench", ctx.state["render_sha256"])
        return f"{ctx.state['wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        deadline = ctx.clock() + 30.0
        while ctx.clock() < deadline:
            ctx.sleep(1.0)
            frame = _rgb(capture(ctx, "04-quit.png"))
            if desktop.is_menubar_candidate(frame) and desktop.is_trash_drawn(frame):
                return "finder"
        raise RuntimeError("the Finder desktop did not return after CINEBENCH quit")

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("render", render),
            journey.JourneyStep("quit", quit_app))


# --- iTunes ---------------------------------------------------------------------------------

def itunes_converting(banner: str) -> bool:
    return "converting" in banner.lower()


def itunes_complete(banner: str, footer: str) -> bool:
    """Both 30 s songs are listed and the progress banner has gone."""
    return not itunes_converting(banner) and re.search(r"\b1:00\b", footer) is not None


# iTunes at 640x480, at the window position saved on the seed disk.
ITUNES_BANNER = (201, 76, 437, 120)
ITUNES_FOOTER = (218, 421, 475, 444)


def itunes_steps() -> tuple[journey.JourneyStep, ...]:
    """The seed's library holds the disc's Fixture.aiff, with 160 kbps MP3 already chosen."""
    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_path([SYSTEM_VOLUME, APPS_FOLDER, "iTunes"], timeout=45.0)
        ctx.finder.open_app("iTunes", parent_title="iTunes", app_process_name="iTunes",
                            timeout=60.0, close_to_desktop_first=False)
        ctx.sleep(3.0)
        footer = ocr.read_region(capture(ctx, "01-library.png"), ITUNES_FOOTER, psm=7).text
        if "0:30" not in footer:
            raise ocr.OcrUnmeasured(f"expected only the 30 s fixture in the library; read {footer!r}")
        return footer

    def choose(ctx: journey.JourneyContext) -> str:
        ctx.driver.vnc.held_drag(269, 10, 305, 49, settle=0.45, hold=0.6)      # Convert to MP3...
        ctx.sleep(2.0)
        ctx.driver.type_text("Fixture", delay=0.06)
        ctx.sleep(0.8)
        # The selected name is white on black, which OCR misses; the output hash proves the input.
        volume = ocr.read_region(capture(ctx, "02-choose.png"), (142, 142, 298, 160), psm=7).text
        if "iTunes204" not in volume.replace(" ", ""):
            raise ocr.OcrUnmeasured(f"the file chooser is not at the iTunes204 disc: {volume!r}")
        return "Fixture.aiff"

    def convert(ctx: journey.JourneyContext) -> str:
        """Choose until the banner has shown and dropped "Converting" and both songs are listed."""
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.vnc.click(477, 366)
        seen = False
        while ctx.clock() - t0 < 180.0:
            frame = capture(ctx, "03-progress.png")
            now = ctx.clock()       # before OCR, so its cost is not charged to the encoder
            banner = ocr.read_region(frame, ITUNES_BANNER).text
            if itunes_converting(banner):
                seen = True
            elif seen and itunes_complete(
                    banner, ocr.read_region(frame, ITUNES_FOOTER, psm=7).text):
                break
            ctx.sleep(0.15)
        else:
            raise ocr.OcrUnmeasured(f"conversion did not finish in 180 s (started: {seen})")
        ctx.state["wall_s"] = round(now - t0, 3)
        ctx.state["cpu_s"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        capture(ctx, "04-converted.png")
        return f"{ctx.state['wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="itunes_quit", timeout=30.0,
                            enforce_guards=False)      # its own file chooser counts as an alert
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("choose", choose),
            journey.JourneyStep("convert", convert),
            journey.JourneyStep("quit", quit_app))


# --- iMovie ---------------------------------------------------------------------------------

def imovie_steps() -> tuple[journey.JourneyStep, ...]:
    """The seed's last project holds Fixture.dv on its timeline; iMovie reopens it on launch."""
    def front(ctx: journey.JourneyContext, title: str) -> None:
        ctx.driver.wait_for(
            lambda s: s.front_window() is not None and s.front_window().title == title,
            step=f"imovie_{title}", timeout=45.0, enforce_guards=False)

    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_path([SYSTEM_VOLUME, "iMovie"], timeout=45.0)
        # The child has the same title. Require a different Finder window.
        ctx.finder.open_folder("iMovie", parent_title="iMovie", reopen=True, reissue=0,
                               select_settle=1.0)
        finder.dispatch_open(ctx.driver, "iMovie", parent_title="iMovie",
                             select_settle=1.0, clear=False)
        front(ctx, "Main")
        ctx.sleep(2.0)
        capture(ctx, "01-project.png")
        return "Main"

    def choose_preset(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-e")
        front(ctx, "Export Movie")
        ctx.driver.vnc.held_drag(519, 155, 475, 171, settle=0.45, hold=0.45)   # To QuickTime
        ctx.sleep(0.65)
        ctx.driver.vnc.held_drag(625, 198, 528, 246, settle=0.45, hold=0.45)   # CD-ROM, Medium
        ctx.sleep(0.65)
        preset = ocr.read_region(capture(ctx, "02-preset.png"), (420, 190, 618, 207),
                                 psm=7).text.lower()
        if "cd-rom" not in preset or "medium" not in preset:
            raise ocr.OcrUnmeasured(f"expected CD-ROM Movie, Medium; read {preset!r}")
        ctx.driver.key("enter")
        front(ctx, "Export QuickTime\u2122 Movie")
        ctx.driver.type_text(IMOVIE_EXPORT, delay=0.04)
        capture(ctx, "03-save.png")
        return preset

    def export(ctx: journey.JourneyContext) -> str:
        """Save until the main window is first visible again.

        iMovie blacks out the screen while encoding. The published figures poll one patch of the
        clip shelf every 0.25 s plus capture time, so this keeps that cadence.
        """
        ctx.state["frames"] = frames = []
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.key("enter")
        dark, returned, last_dark = False, None, None
        while ctx.clock() - t0 < 180.0:
            image = _rgb(capture(ctx, "04-progress.png")).crop((157, 38, 207, 67))
            now = round(ctx.clock() - t0, 3)
            share = sum(max(p) > 160 for p in image.getdata()) / (image.width * image.height)
            frames.append([now, round(share, 3)])
            if share < 0.02:
                dark, returned, last_dark = True, None, now
            elif dark and share > 0.8:
                if returned is not None:        # two bright samples: not a flash
                    break
                returned = now
            else:
                returned = None
            ctx.sleep(0.25)
        else:
            raise RuntimeError(f"export completion was not seen: {frames[-8:]}")
        ctx.state.update(wall_s=returned, wall_bracket_s=[last_dark, returned],
                         cpu_s=round(emulator_cpu_seconds(ctx) - cpu0, 3))
        capture(ctx, "05-exported.png")
        return f"{returned}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="imovie_quit", timeout=30.0,
                            enforce_guards=False)
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("choose_preset", choose_preset),
            journey.JourneyStep("export", export),
            journey.JourneyStep("quit", quit_app))


# --- Photoshop ------------------------------------------------------------------------------

# Document canvas at 6.25% zoom, clear of its scroll bars; the settings dialog covers half of it.
PHOTOSHOP_CANVAS = (69, 78, 325, 334)
# The Amount and Radius fields reading 150 and 5.0. OCR takes this 5 for a 3.
PHOTOSHOP_FIELDS = (232, 308, 320, 386)
PHOTOSHOP_FIELDS_SHA256 = "db1deeb9634844ec4a3c82edad143e15aa7aecb2e225d7f26e409448266ebfb0"


def photoshop_steps() -> tuple[journey.JourneyStep, ...]:
    """Use host frames after dispatch. Photoshop responds slowly while loading and filtering."""
    def expect(ctx: journey.JourneyContext, name: str, box: tuple[int, int, int, int],
               text: str, timeout: float) -> None:
        deadline = ctx.clock() + timeout
        while True:
            seen = ocr.read_region(capture(ctx, name), box).text
            if text.lower() in seen.lower():
                return
            if ctx.clock() > deadline:
                raise ocr.OcrUnmeasured(f"{name}: {text!r} not on screen; read {seen!r}")
            ctx.sleep(0.5)

    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_path([SYSTEM_VOLUME, APPS_FOLDER, "Adobe Photoshop 7"], timeout=45.0)
        finder.dispatch_open(ctx.driver, "Adobe Photoshop 7.0", parent_title="Adobe Photoshop 7",
                             select_settle=1.0, clear=False)
        expect(ctx, "01-color-settings.png", (69, 60, 571, 226), "Color settings", 90.0)
        ctx.driver.key("return")        # No: keep the default colour settings
        ctx.sleep(4.0)
        return "ready"

    def open_image(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-o")
        expect(ctx, "02-open.png", (57, 80, 580, 330), "All Readable Documents", 30.0)
        ctx.driver.key("super-d")       # Desktop: the disc is its first entry
        ctx.sleep(1.5)
        ctx.driver.type_text("PSBench", delay=0.06)
        ctx.sleep(0.8)
        ctx.driver.key("return")
        expect(ctx, "03-disc.png", (70, 113, 274, 137), "Bench", 20.0)
        ctx.sleep(1.0)
        ctx.driver.key("return")
        expect(ctx, "04-image.png", (120, 60, 315, 75), "Filter Bench", 60.0)
        ctx.sleep(4.0)                  # the first paint of the canvas
        ctx.state["before_sha256"] = _canvas_sha(capture(ctx, "04-image.png"))
        return "opened"

    def settings(ctx: journey.JourneyContext) -> str:
        vnc, button = ctx.driver.vnc, ctx.session._rpc_client.input_button
        vnc.pointer_move(285, 10)
        ctx.sleep(0.6)
        button(0, 1)
        try:                            # Filter > Sharpen > Unsharp Mask...
            for x, y in ((320, 216), (480, 216), (520, 264)):
                ctx.sleep(1.2)
                vnc.pointer_move(x, y)
            ctx.sleep(0.8)
        finally:
            button(0, 0)
        expect(ctx, "05-dialog.png", (152, 32, 486, 50), "Unsharp Mask", 20.0)
        for value in ("150", "5.0", "0"):
            ctx.driver.type_text(value, delay=0.08)
            if value != "0":
                ctx.driver.key("tab")
        ctx.sleep(3.0)                  # the preview settles before the clock starts
        frame = capture(ctx, "06-settings.png")
        seen = hashlib.sha256(_rgb(frame).crop(PHOTOSHOP_FIELDS).tobytes()).hexdigest()
        if seen != PHOTOSHOP_FIELDS_SHA256:
            raise RuntimeError("Unsharp Mask does not show Amount 150 and Radius 5.0")
        return "150/5.0/0"

    def filter_image(ctx: journey.JourneyContext) -> str:
        """Return until the canvas is painted without the dialog over it."""
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.key("return")
        changes: list[list[Any]] = []
        while ctx.clock() - t0 < 120.0:
            frame = capture(ctx, "07-progress.png")
            now, sha = round(ctx.clock() - t0, 3), _canvas_sha(frame)
            if not changes or changes[-1][1] != sha:
                changes.append([now, sha])
            # Done when the last change is not the frame Return was pressed on and has held 3 s.
            elif len(changes) > 1 and now - changes[-1][0] > 3.0:
                break
            ctx.sleep(0.05)
        else:
            raise RuntimeError(f"the filtered canvas did not settle: {changes}")
        ctx.state.update(wall_s=changes[-1][0], canvas_changes=changes,
                         after_sha256=changes[-1][1])
        # Includes the 3 s settle, so it is an upper bound.
        ctx.state["cpu_s_max"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        capture(ctx, "08-filtered.png")
        if ctx.state["after_sha256"] == ctx.state["before_sha256"]:
            raise RuntimeError("the filter left the canvas unchanged")
        require_image("photoshop", ctx.state["after_sha256"])
        return f"{ctx.state['wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        ctx.sleep(2.0)
        capture(ctx, "09-quit.png")
        ctx.driver.key("super-d")       # Don't Save
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="photoshop_quit",
                            timeout=60.0, enforce_guards=False)
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("open_image", open_image),
            journey.JourneyStep("settings", settings),
            journey.JourneyStep("filter", filter_image),
            journey.JourneyStep("quit", quit_app))


def _canvas_sha(path: Path) -> str:
    return hashlib.sha256(_rgb(path).crop(PHOTOSHOP_CANVAS).tobytes()).hexdigest()


# --- Fractal Carbon -------------------------------------------------------------------------

def fractal_steps(from_disc: bool = False) -> tuple[journey.JourneyStep, ...]:
    """The application renders on launch and prints its own time and rate in the window title."""
    def launch(ctx: journey.JourneyContext) -> str:
        if from_disc:
            ctx.finder.open_path([fractal.VOLUME_NAME], timeout=45.0)
            parent = fractal.VOLUME_NAME
        else:
            ctx.finder.open_path([SYSTEM_VOLUME, "Benchmarks"], timeout=45.0)
            parent = "Benchmarks"
        finder.dispatch_open(ctx.driver, "AltiVec", parent_title=parent,
                             select_settle=1.0, clear=False)
        snap = ctx.driver.wait_for(lambda s: fractal._find_render_window(s) is not None,
                                   step="fractal_render", timeout=180.0, poll=0.5,
                                   enforce_guards=False)
        elapsed, mflops = fractal._find_render_window(snap)[1]
        frame = capture(ctx, "01-render.png")
        ctx.state.update(guest_elapsed_s=elapsed, mflops=mflops,
                         canvas=fractal.compute_canvas_digest(frame))
        require_image("fractal", ctx.state["canvas"]["sha256"])
        return f"{mflops} MFlops"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="fractal_quit",
                            timeout=30.0, enforce_guards=False)
        return "finder"

    return (journey.JourneyStep("render", launch), journey.JourneyStep("quit", quit_app))


@contextlib.contextmanager
def fractal_media(disk: Path) -> Iterator[tuple[Path, Path]]:
    """A private disk clone with CarbonLib 1.6, and a disc holding the application."""
    with tempfile.TemporaryDirectory(prefix="ns-bench-fractal-") as work:
        clone, disc = Path(work) / "system-cl16.dsk", Path(work) / "fractal-carbon.img"
        fractal.prepare_carbonlib16_disk(disk, fractal.DEFAULT_CARBONLIB_BIN, clone)
        fractal.stage_fractal_disc(fractal.DEFAULT_FRACTAL_HQX, disc)
        yield clone, disc


def stream_hashes(path: Path, *codec: str) -> list[str]:
    out = subprocess.run(
        ["ffmpeg", "-v", "error", "-xerror", "-i", str(path), "-map", "0:v:0", "-map", "0:a:0",
         *codec, "-f", "streamhash", "-hash", "sha256", "-"],
        capture_output=True, text=True, check=True).stdout
    return [line.rsplit("=", 1)[-1] for line in out.split()]


def verify_imovie(pctx: app_runner.PostRunContext) -> dict[str, Any]:
    path, data = export_one(pctx, IMOVIE_EXPORT)
    encoded, decoded = stream_hashes(path, "-c", "copy"), stream_hashes(path)
    failures = []
    if len(data) != IMOVIE_EXPORT_SIZE:
        failures.append(f"export is {len(data)} bytes, expected {IMOVIE_EXPORT_SIZE}")
    if not encoded[0].startswith(IMOVIE_VIDEO_SHA256_PREFIX):
        failures.append(f"H.263 stream {encoded[0]} is not {IMOVIE_VIDEO_SHA256_PREFIX}...")
    return {"fields": {"export_bytes": len(data), "encoded_sha256": encoded,
                       "decoded_sha256": decoded}, "failures": failures}


def verify_itunes(pctx: app_runner.PostRunContext) -> dict[str, Any]:
    _, data = export_one(pctx, ITUNES_MP3)
    digest = hashlib.sha256(data).hexdigest()
    failures = [] if digest.startswith(ITUNES_MP3_SHA256_PREFIX) else [
        f"MP3 {digest} is not {ITUNES_MP3_SHA256_PREFIX}..."]
    return {"fields": {"mp3_bytes": len(data), "mp3_sha256": digest}, "failures": failures}


# --- Running --------------------------------------------------------------------------------

def loadgate(*args: str, log: Path) -> str:
    env = dict(os.environ, NS_LOADGATE_MAX=str(MAX_LOAD5))
    done = subprocess.run([str(LOADGATE), args[0], "--log", str(log), *args[1:]],
                          env=env, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"UNMEASURED: ns-loadgate {args[0]} rc={done.returncode}: "
                         f"{(done.stdout + done.stderr).strip()[-400:]}")
    return done.stdout.strip()


def unqualified_reasons(result: dict[str, Any]) -> list[str]:
    """Why a ``--measure`` run is not a measurement; empty when it is one."""
    reasons = []
    if result["verdict"] != "PASS":
        reasons.append(f"verdict {result['verdict']}")
    load5 = re.search(r"load5=([\d.]+)", str(result["load_post"]))
    if load5 is None or float(load5[1]) > MAX_LOAD5:
        reasons.append(f"host load after the run: {result['load_post']}")
    if result["display_settings_outside_suite"]:
        reasons.append("display settings from outside the suite: "
                       + ", ".join(result["display_settings_outside_suite"]))
    if result["capture_retries"]:   # each one can add most of a second to the timed interval
        reasons.append(f"{result['capture_retries']} repeated screen captures")
    return reasons


VERIFIERS = {"finder-copy": verify_finder_copy, "itunes": verify_itunes, "imovie": verify_imovie}
# workload -> (disk asset, disc asset) in tools/assets.toml
MEDIA: dict[str, tuple[str, str | None]] = {
    "startup": ("disk-bench-clean", None),
    "finder-copy": ("disk-bench-clean", None),
    "speedometer": ("disk-ref-922", None),
    "macbench": ("disk-ref-922", "disc-macbench5"),
    "cinebench": ("disk-ref-922", None),
    "itunes": ("disk-ref-922", "disc-bench-itunes"),
    "imovie": ("disk-ref-922", None),
    "photoshop": ("disk-ref-922", "disc-bench-photoshop"),
    "fractal": ("disk-ref-922", None),
}
WORKLOADS = tuple(MEDIA)


def build_spec(workload: str, disc: Path | None, disc_volume: str,
               env_extra: dict[str, str] | None = None, passes: int = 1,
               profile: str = PROFILE) -> app_runner.AppWorkloadSpec:
    env = {"NS_M18_GUEST_VM_OFF": "0", "NS_UI_AUTH": "1", "NS_SDL_HIDE_WINDOW": "1"}
    if disc is not None:
        env.update(NS_M18_ATAPI_DEVICE="1", NS_M18_ATAPI_IMAGE=str(disc))
    if workload == "fractal":
        env["NS_ALTIVEC_FALLBACK_CENSUS"] = "1"     # on in every published Fractal figure
    env.update(env_extra or {})
    screen = {"macbench": "win/800/600", "imovie": "win/1024/768"}.get(workload, "win/640/480")
    steps: Callable[[], tuple[journey.JourneyStep, ...]] = {
        "startup": tuple,       # run_startup drives the boot itself
        "finder-copy": finder_copy_steps,
        "speedometer": lambda: speedometer_steps(disc_volume if disc is not None else None, passes),
        "macbench": macbench_steps,
        "itunes": itunes_steps,
        "imovie": imovie_steps,
        "cinebench": lambda: cinebench_steps(from_disc=disc is not None),
        "photoshop": photoshop_steps,
        "fractal": lambda: fractal_steps(from_disc=disc is not None),
    }[workload]
    args = ("--screen", screen)
    if workload == "imovie":
        args = (*args, "--mousebus", "adb")
    return app_runner.AppWorkloadSpec(
        name=f"bench-{workload}", profile=profile, runner_name="bench_suite",
        # Finder setup and measured steps share one benchmark session.
        finder_shadow=False,
        extra_env=env, emulator_args=args,
        journey_builder=lambda: journey.JourneySpec(
            f"bench-{workload}", (journey.JourneyStep("attach_rpc", attach_rpc), *steps()), profile),
        post_run_verifier=VERIFIERS.get(workload),
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("workload", choices=WORKLOADS)
    ap.add_argument("--disk", type=Path, help="source system disk (cloned per run); "
                    "default: the workload's asset in tools/assets.toml")
    ap.add_argument("--disc", type=Path, help="read-only optical image; default as for --disk")
    ap.add_argument("--disc-volume", default="Speedometer")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--passes", type=int, default=1,
                    help="speedometer only: suite passes in one session (published: 1)")
    ap.add_argument("--measure", action="store_true")
    ap.add_argument("--env", action="append", default=[], metavar="K=V",
                    type=lambda v: tuple(v.split("=", 1)), help="extra emulator environment")
    ap.add_argument("--display", choices=(*sorted(DISPLAY_ENV), "published"), default=DEFAULT_DISPLAY,
                    help="display adapter (default: %(default)s); 'published' is the profile and "
                    "adapter of the workload's December 28 RC4 figures")
    ap.add_argument("--timeout", type=int, default=600)
    args = ap.parse_args(argv)
    if args.measure and os.environ.get("NS_BOOT_ADMITTED") != "exclusive":
        ap.error("--measure must run under tools/ns-host-lease exclusive --measurement")

    profile, wanted, display_env = display_setup(args.workload, args.display)
    env = {**display_env, **dict(args.env)}
    disk_asset, disc_asset = MEDIA[args.workload]
    args.disk = args.disk or app_runner.resolve_disk_asset(disk_asset)
    if args.disc is None and disc_asset:
        args.disc = app_runner.resolve_disk_asset(disc_asset)

    suite_env = build_spec(args.workload, args.disc, args.disc_volume, display_env).extra_env
    outside = outside_display_settings(suite_env, dict(args.env))
    # "published" can boot another profile than the plain adapter choice, so it is named as well.
    label = wanted if args.display == wanted else f"{args.display}-{wanted}"
    outs = [args.out / f"{args.workload}-{label}-{n:02d}" for n in range(1, args.runs + 1)]
    if taken := [str(out) for out in outs if out.exists()]:
        ap.error(f"results already exist, choose another --out: {', '.join(taken)}")

    worst = 0
    for n, out in enumerate(outs, 1):
        out.mkdir(parents=True, exist_ok=False)
        extra: dict[str, Any] = {"workload": args.workload, "run": n, "profile": profile,
                                 "display_option": args.display, "display_wanted": wanted,
                                 "timing": "UNQUALIFIED", "disk": str(args.disk), "env": env,
                                 "env_inherited": {k: v for k, v in sorted(os.environ.items())
                                                   if k.startswith("NS_")},
                                 "display_settings_outside_suite": outside}
        retries = console_frame.ConsoleFrameClient.sender_gone_retries
        gate_log = out / "loadgate.log"
        if args.measure:
            loadgate("wait", log=gate_log)
            extra["load_pre"] = loadgate("sample", "--phase", "pre", log=gate_log)
        started = time.monotonic()
        if args.workload == "startup":
            result = run_startup(out, args.disk, args.disc, extra, args.timeout)
        else:
            if args.workload == "fractal" and args.disc is None:
                media = (contextlib.nullcontext((args.disk, None))
                         if fractal.disk_has_carbonlib16_and_app(args.disk)
                         else fractal_media(args.disk))
            else:
                media = contextlib.nullcontext((args.disk, args.disc))
            with media as (disk, disc):
                result = app_runner.run_app_workload(
                    build_spec(args.workload, disc, args.disc_volume, extra["env"], args.passes,
                               profile),
                    out,
                    source_disk=disk, timeout=args.timeout, extra_result_fields=extra)
        log = out / "boot.log"
        check_display(result, log.read_text(errors="replace") if log.is_file() else "", wanted)
        result["capture_retries"] = (console_frame.ConsoleFrameClient.sender_gone_retries
                                     - retries)
        result["session_wall_s"] = round(time.monotonic() - started, 1)
        if args.measure:
            journey.write_result(out, result)       # the sample below can abort the process
            result["load_post"] = loadgate("sample", "--phase", "post", log=gate_log)
            result["unqualified"] = unqualified_reasons(result)
            result["timing"] = "UNQUALIFIED" if result["unqualified"] else "MEASURED"
        journey.write_result(out, result)
        print(json.dumps({k: result.get(k) for k in
                          ("workload", "run", "verdict", "timing", "unqualified", "display_option", "display", "state", "error",
                           "load_pre", "load_post", "item_counts")}, indent=2), flush=True)
        worst = max(worst, int(result["exit_code"]))
    return worst


if __name__ == "__main__":
    raise SystemExit(main())
