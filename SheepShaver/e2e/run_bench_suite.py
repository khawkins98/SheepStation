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

Photoshop and Fractal Carbon keep their own runners.

A run is timing-qualified only with ``--measure``, which refuses to start unless it is under
``ns-host-lease exclusive``, waits on ns-loadgate and samples host load during the run. Without
it a run only proves the driver works: the result says ``timing: UNQUALIFIED``.

Scores are read from the screenshot by a person (or a separate parser): 7-9 px Geneva defeats
OCR digit by digit, so this runner never prints an OCR guess as a score.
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

import run_cinebench_ab as desktop  # noqa: E402  (640x480 desktop detectors)
from sse2e import app_runner, failure_bundle, fast_path, finder, hfs_extract  # noqa: E402
from sse2e import journey, ocr, session, uidump, vm_policy  # noqa: E402

PROFILE = "newworld-native-product-v0228"
LOADGATE = TOOLS_DIR / "diagnostics" / "ns-loadgate.sh"
MAX_LOAD5 = 4.0

SYSTEM_VOLUME = "untitled"
CINEBENCH_VOLUME = "ClassicBench"
APPS_FOLDER = "Applications (Mac OS 9)"
MACBENCH_FOLDER = "MacBench\u00ae 5.0 \u0192"
MACBENCH_APP = "MacBench\u00ae 5.0"

# The fixture, encoder and preset are fixed, so a correct run reproduces these bytes exactly.
ITUNES_MP3 = "Fixture.mp3"
ITUNES_MP3_SHA256_PREFIX = "d8d3cbd0"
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


def attach_rpc(ctx: journey.JourneyContext) -> str:
    """File-poll snapshots omit the foreground process that Finder navigation waits on."""
    ctx.driver.use_rpc_snapshots(ctx.driver.session.attach_rpc())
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
    spec = build_spec("startup", disc, "")
    dump = out / "ui"
    dump.mkdir()
    with tempfile.TemporaryDirectory(prefix="ns-bench-startup-") as work:
        sess = session.GuestSession(
            disk, dump, profile=PROFILE, extra_env=spec.extra_env,
            emulator_args=spec.emulator_args, timeout=timeout,
            allow_exclusive_admission=True, clone_dest=Path(work) / "system.dsk", su_mode="off")
        try:
            pid = sess.start().emulator_pid
            start = process_start_epoch(pid)
            console = sess.attach_console(timeout=15.0)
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

def _copy_dialog(snap: uidump.Snapshot) -> uidump.Window | None:
    return next((w for w in snap.windows
                 if (w.title or "").startswith("Copy") and w.visible), None)


def finder_copy_steps() -> tuple[journey.JourneyStep, ...]:
    def select(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_volume(SYSTEM_VOLUME, timeout=30.0)
        ctx.driver.type_text("System Folder", delay=0.06)
        ctx.sleep(1.0)
        capture(ctx, "01-selected.png")
        return "System Folder"

    def duplicate(ctx: journey.JourneyContext) -> str:
        cpu0, t0 = emulator_cpu_seconds(ctx), ctx.clock()
        ctx.driver.key("super-d")
        ctx.driver.wait_for(lambda s: _copy_dialog(s) is not None,
                            step="copy_dialog_open", timeout=20.0, poll=0.05)
        capture(ctx, "02-copying.png")
        ctx.driver.wait_for(lambda s: _copy_dialog(s) is None,
                            step="copy_dialog_closed", timeout=120.0, poll=0.05)
        ctx.state["wall_s"] = round(ctx.clock() - t0, 3)
        ctx.state["cpu_s"] = round(emulator_cpu_seconds(ctx) - cpu0, 3)
        ctx.sleep(1.5)
        capture(ctx, "03-done.png")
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
    if counts["System Folder copy"] < 1800:
        failures.append(f"duplicate is incomplete: {counts}")
    return {"fields": {"item_counts": counts}, "failures": failures}


# --- Speedometer ----------------------------------------------------------------------------

def speedometer_steps(volume: str) -> tuple[journey.JourneyStep, ...]:
    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_volume(volume, timeout=30.0)
        ctx.finder.open_app("Speedometer 4.02", parent_title=volume,
                            app_process_name="Speedometer 4.02", timeout=45.0)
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
        ctx.driver.wait_for(lambda s: s.modal_active, step="choose_disk", timeout=20.0)
        capture(ctx, "03-choose-disk.png")
        ctx.driver.key("super-d")   # step off the read-only disc to the system disk
        ctx.sleep(0.8)
        capture(ctx, "04-disk-chosen.png")
        t0 = ctx.clock()
        ctx.driver.key("enter")
        ctx.driver.wait_for(
            lambda s: any("All Done" in (w.title or "") for w in s.windows),
            step="suite_done", timeout=180.0, poll=0.25)
        ctx.state["suite_wall_s"] = round(ctx.clock() - t0, 3)
        capture(ctx, "05-all-done.png")
        ctx.driver.key("enter")
        ctx.sleep(1.5)
        capture(ctx, "06-results.png")
        return f"{ctx.state['suite_wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.finder.quit_to_finder(app_name="Speedometer 4.02", save_policy="discard")
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("run_suite", run_suite),
            journey.JourneyStep("quit", quit_app))


# --- MacBench -------------------------------------------------------------------------------

def macbench_steps() -> tuple[journey.JourneyStep, ...]:
    def launch(ctx: journey.JourneyContext) -> str:
        screen = ctx.driver.snapshot().raw.get("screen")
        if screen != {"width": 800, "height": 600, "depth": 32}:
            raise RuntimeError(f"MacBench needs 800x600x32, guest reports {screen}")
        ctx.finder.open_path([SYSTEM_VOLUME, MACBENCH_FOLDER])
        ctx.finder.open_app(MACBENCH_APP, parent_title=MACBENCH_FOLDER,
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

def cinebench_steps() -> tuple[journey.JourneyStep, ...]:
    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_path([CINEBENCH_VOLUME, "CINEBENCH 2003"])
        ctx.finder.open_app("CINEBENCH 2003", parent_title="CINEBENCH 2003",
                            app_process_name="CINEBENCH 2003", timeout=60.0,
                            close_to_desktop_first=False)
        deadline = ctx.clock() + 45.0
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
        return f"{ctx.state['wall_s']}s"

    def quit_app(ctx: journey.JourneyContext) -> str:
        ctx.driver.key("super-q")
        ctx.sleep(1.5)
        capture(ctx, "04-quit.png")
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="cinebench_quit",
                            timeout=30.0)
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("render", render),
            journey.JourneyStep("quit", quit_app))


# --- iTunes ---------------------------------------------------------------------------------

def itunes_converting(banner: str) -> bool:
    return "converting" in banner.lower()


def itunes_complete(banner: str, footer: str) -> bool:
    """Both 30 s songs are listed and the progress banner has gone."""
    return not itunes_converting(banner) and re.search(r"\b1:00\b", footer) is not None


# --- iMovie ---------------------------------------------------------------------------------

def imovie_steps() -> tuple[journey.JourneyStep, ...]:
    """The seed's last project holds Fixture.dv on its timeline; iMovie reopens it on launch."""
    def front(ctx: journey.JourneyContext, title: str) -> None:
        ctx.driver.wait_for(
            lambda s: s.front_window() is not None and s.front_window().title == title,
            step=f"imovie_{title}", timeout=45.0, enforce_guards=False)

    def launch(ctx: journey.JourneyContext) -> str:
        ctx.finder.open_path([SYSTEM_VOLUME, APPS_FOLDER, "iMovie"])
        ctx.finder.open_app("iMovie", parent_title="iMovie", app_process_name="iMovie",
                            timeout=60.0, close_to_desktop_first=False)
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
            raise RuntimeError(f"expected CD-ROM Movie, Medium; read {preset!r}")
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
        ctx.driver.wait_for(lambda s: finder.is_finder_owner(s), step="imovie_quit", timeout=30.0)
        return "finder"

    return (journey.JourneyStep("launch", launch),
            journey.JourneyStep("choose_preset", choose_preset),
            journey.JourneyStep("export", export),
            journey.JourneyStep("quit", quit_app))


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


VERIFIERS = {"finder-copy": verify_finder_copy, "itunes": verify_itunes, "imovie": verify_imovie}
WORKLOADS = ("startup", "finder-copy", "speedometer", "macbench", "cinebench", "imovie")


def build_spec(workload: str, disc: Path | None, disc_volume: str) -> app_runner.AppWorkloadSpec:
    env = {"NS_M18_GUEST_VM_OFF": "0", "NS_UI_AUTH": "1", "NS_SDL_HIDE_WINDOW": "1"}
    if disc is not None:
        env.update(NS_M18_ATAPI_DEVICE="1", NS_M18_ATAPI_IMAGE=str(disc))
    screen = {"macbench": "win/800/600", "imovie": "win/1024/768"}.get(workload, "win/640/480")
    steps: Callable[[], tuple[journey.JourneyStep, ...]] = {
        "startup": tuple,       # run_startup drives the boot itself
        "finder-copy": finder_copy_steps,
        "speedometer": lambda: speedometer_steps(disc_volume),
        "macbench": macbench_steps,
        "imovie": imovie_steps,
        "cinebench": cinebench_steps,
    }[workload]
    return app_runner.AppWorkloadSpec(
        name=f"bench-{workload}", profile=PROFILE, runner_name="bench_suite",
        extra_env=env, emulator_args=("--screen", screen),
        journey_builder=lambda: journey.JourneySpec(
            f"bench-{workload}", (journey.JourneyStep("attach_rpc", attach_rpc), *steps()), PROFILE),
        post_run_verifier=VERIFIERS.get(workload),
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("workload", choices=WORKLOADS)
    ap.add_argument("--disk", type=Path, required=True, help="source system disk (cloned per run)")
    ap.add_argument("--disc", type=Path, help="read-only optical image")
    ap.add_argument("--disc-volume", default="Speedometer")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--measure", action="store_true")
    ap.add_argument("--timeout", type=int, default=600)
    args = ap.parse_args(argv)
    if args.measure and os.environ.get("NS_BOOT_ADMITTED") != "exclusive":
        ap.error("--measure must run under tools/ns-host-lease exclusive --measurement")

    worst = 0
    for n in range(1, args.runs + 1):
        out = args.out / f"{args.workload}-{n:02d}"
        out.mkdir(parents=True, exist_ok=False)
        extra: dict[str, Any] = {"workload": args.workload, "run": n,
                                 "timing": "UNQUALIFIED", "disk": str(args.disk)}
        gate_log = out / "loadgate.log"
        if args.measure:
            loadgate("wait", log=gate_log)
            extra["load_pre"] = loadgate("sample", "--phase", "pre", log=gate_log)
        started = time.monotonic()
        if args.workload == "startup":
            result = run_startup(out, args.disk, args.disc, extra, args.timeout)
        else:
            result = app_runner.run_app_workload(
                build_spec(args.workload, args.disc, args.disc_volume), out,
                source_disk=args.disk, timeout=args.timeout, extra_result_fields=extra)
        if args.measure:
            result["load_post"] = loadgate("sample", "--phase", "post", log=gate_log)
            result["timing"] = "MEASURED"
        result["session_wall_s"] = round(time.monotonic() - started, 1)
        journey.write_result(out, result)
        print(json.dumps({k: result.get(k) for k in
                          ("workload", "run", "verdict", "timing", "state", "error",
                           "load_pre", "load_post", "item_counts")}, indent=2), flush=True)
        worst = max(worst, int(result["exit_code"]))
    return worst


if __name__ == "__main__":
    raise SystemExit(main())
