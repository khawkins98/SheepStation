#!/usr/bin/env python3
"""Wave 3 integrated SheepStation Display end-to-end qualification harness.

Qualifies one locked integrated SheepShaver binary (Phases 1 + 2 + 3 + 4 compiled
together on Mac OS 9.2.2 + ROM v02.28, profile newworld-native-product-v0228,
Coherent Memory, Apple silicon macOS arm64) across all six Wave 3 release gates:

  1. Clean iso-922 Install/Boot -> Finder on newworld-native-product-v0228 with
     SheepStation Display (NS_SHEEPSTATION_DISPLAY=1) under BOTH
     NS_SHEEPSTATION_DISPLAY_ACCEL=on and NS_SHEEPSTATION_DISPLAY_ACCEL=off:
       - Clean optical iso-922 boot to CD Finder + full Mac OS 9.2.2 installation
         onto a preformatted 2 GiB HFS+ target disk + clean Cuda POWERDOWN.
       - ISO-free first boot of the freshly installed 9.2.2 disk to Finder +
         Mac OS Setup Assistant dismissal + in-band NameRegistryLib
         SheepStation,Display identity & QdAccelProbe bit-exact oracle +
         1-pixel NEG_CONTROL + clean Cuda POWERDOWN.

  2. Live Resolution/Depth Change + Injected Reopen Failure Recovery with 2D
     Accel Active (NS_SHEEPSTATION_DISPLAY=1, NS_SHEEPSTATION_DISPLAY_ACCEL=on):
       - Live resolution (800x600 -> 1024x768 -> 1280x800 -> 1024x768) and depth
         (32 -> 8 -> 16 -> 32-bit) transitions plus NS_VIDEO_REOPEN_FAIL_TEST
         single-failure (1280x800:once -> prior 1024x768x32, VM on & VM off) and
         double-failure (1440x900:twice -> safe_fallback 640x480x32, VM on)
         recovery without exit(), verifying VideoDisplayModeGeneration() bumps,
         [SHEEPSTATION-QD2D] cache invalidation, zero stale BAR0 writes, and
         post-recovery bit-exact QdAccelProbe equivalence (invalid_requests=0).

  3. Authentic Finder Special -> Restart (same emu_pid) + Clean Cuda POWERDOWN:
       - Gen-1 QdAccelProbe -> authentic Finder Special -> Restart on identical
         emu_pid/start_token -> verifies resident SheepMem disarm on restart,
         Gen-2 re-arm after Finder desktop returns, monotonic modeGeneration,
         Gen-2 bit-exact QdAccelProbe, and clean Cuda POWERDOWN (VM on & VM off).

  4. Saved-Session Create/Resume + Non-Destructive Refusals:
       - Captures live saved sessions via RPC_METHOD_SAVE_SNAPSHOT (65) on
         SheepStation Display (stock Apple OpenGL, manifest graphics_adapter
         "sheepstation" + capability version 1) and Standard Display ("default").
       - Verifies non-destructive save refusal when Hosted OpenGL is active,
         non-destructive restore refusal when Hosted OpenGL is active
         (hosted_opengl_active), and non-destructive cross-adapter restore
         refusals (sheepstation <-> default and sheepstation -> rage128),
         proving the saved snapshot bundle on disk is preserved byte-for-byte
         (never deleted), followed by live resume of that exact SheepStation
         Display bundle with healthy post-resume Finder navigation, clean
         DSErrCode [$AF0], and clean Cuda POWERDOWN.

  5. Hosted OpenGL -> Restore Apple OpenGL -> Shutdown -> Rollback:
       - On one persistent private clone of quake3-installed.dsk (preserving all
         8 stock ATI extensions): Install Hosted OpenGL -> run OpenGLTexturedProbe
         with BOTH 2D Accel and Hosted OpenGL active -> Restore Apple OpenGL ->
         clean shutdown -> cold-boot rollback to Standard Display
         (NS_SHEEPSTATION_DISPLAY=0, OpenGLStockProbe) -> cold-boot rollback to
         ATI Rage 128 Pro (NS_M18_DEV_ATI=1) via run_ati_video.py regression +
         clean product-profile Cuda POWERDOWN, plus live silicon-sheep
         --acceptance CLI and Rust/Vitest/C++ witnesses for per-adapter
         remembered geometry and Radeon R100 profile retention.

  6. Clean Host & Canonical Fixture Integrity Verification:
       - Verifies ss-reap.sh --list shows zero active or orphaned wrappers from
         w3-qualification, and re-verifies full SHA-256 checksums of both
         canonical quake3-installed.dsk fixtures equal
         3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f.
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import os
from pathlib import Path
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
SHEEP = TOOLS / "sheep"
BUILD_IDENTITY = TOOLS / "core" / "build-identity"
SS_FASTPATH = TOOLS / "diagnostics" / "ss-fastpath.py"
SS_REAP = TOOLS / "ss-reap.sh"
APM_TOOL = TOOLS / "apm-tool"
EMULATOR_BIN = SHEEPSHAVER / "src" / "Unix" / "SheepShaver"
SILICON_SHEEP_BIN = (
    REPO / "SheepStation" / "src-tauri" / "target" / "release" / "silicon-sheep"
)

if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from sheeplib import preformat  # noqa: E402
from sheeplib.dumps import dumps_root  # noqa: E402
from sse2e.harness_boot import mark_test_boot  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    hilite,
    native_nvram,
    newworld,
    observe,
    rpc,
    shutdown_wait,
    uidump,
    vm_policy,
    volumes,
    waits,
)
from sse2e.disk import copy_pristine  # noqa: E402
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import (  # noqa: E402
    GuestSession,
    LifecycleLeaseGuard,
    OutputReader,
    _has_powerdown_ack,
    attach_console,
    clone_disk,
    file_sha256,
    stop_unbound_relay,
    wait_for_lifecycle_lease,
)

import run_display_baseline as base  # noqa: E402
import run_display_mode_matrix as mode_matrix  # noqa: E402
import run_qd_accel_suite as qd_suite  # noqa: E402
import run_sheepstation_hosted_opengl as gl_matrix  # noqa: E402
import run_siliconsheep_install as installer  # noqa: E402

PROFILE = "newworld-native-product-v0228"
DEFAULT_ARTIFACTS = dumps_root() / "w3-qualification-20261220"

CANONICAL_FIXTURE = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk"
)
ARCHIVE_FIXTURE = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/archive-2026-12-18/quake3-installed.dsk"
)
EXPECTED_FIXTURE_SHA256 = (
    "3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f"
)

MODE_QUAL_PROBE_BIN = SHEEPSHAVER / "build" / "mode-qual-probe" / "ModeQualProbe.bin"
QD_ACCEL_PROBE_BIN = SHEEPSHAVER / "build" / "qd-accel-probe" / "QdAccelProbe.bin"
DISPLAY_NODE_PROBE_BIN = (
    SHEEPSHAVER / "build" / "guest-testbench" / "DisplayNodeProbe.bin"
)
OPENGL_TEXTURED_PROBE_BIN = (
    SHEEPSHAVER / "build" / "guest-testbench" / "OpenGLTexturedProbe.bin"
)
HOSTED_OPENGL_SETUP_ISO = (
    SHEEPSHAVER / "build" / "hosted-opengl-setup" / "Hosted OpenGL Setup.iso"
)

RPC_METHOD_SAVE_SNAPSHOT = 65
RPC_METHOD_GET_SNAPSHOT_STATUS = 66

EXPECTED_QD_PIXEL_RGB24 = "0xd999066ab988a4e6"
EXPECTED_QD_PIXEL_RAW32 = "0x8277479055a4708a"
EXPECTED_QD_ODD_STRIDE = "0x00115ab6ec8c0d95"
EXPECTED_QD_BIG32 = "0x6c8b67e819f16473"

SNAPSHOT_SAVE_OK_RE = re.compile(
    r"^\[SNAPSHOT-SAVE\] status=ok path=(.+) digest=([0-9a-f]+) ram_mb=(\d+)",
    re.M,
)
SNAPSHOT_SAVE_REFUSED_RE = re.compile(
    r"^\[SNAPSHOT-SAVE\] status=refused reason=(.+)$",
    re.M,
)
SNAPSHOT_RESTORE_OK_RE = re.compile(
    r"^\[SNAPSHOT-RESTORE\] status=ok path=(.+) digest=([0-9a-f]+).*ms=(\d+)$",
    re.M,
)
SNAPSHOT_RESTORE_REFUSED_RE = re.compile(
    r"^\[SNAPSHOT-RESTORE\] status=refused reason=(.+)$",
    re.M,
)

ALL_SCENARIOS = (
    "s1_iso922_install",
    "s2_mode_reopen_accel",
    "s3_finder_restart_accel",
    "s4_snapshot_lifecycle",
    "s5_opengl_restore_rollback",
)


class FatalHarnessError(RuntimeError):
    """Non-scored harness or lease identity failure (FATAL-HARNESS)."""


def exact_lease_identity(
    run_dir: Path,
    *,
    min_start: int | None = None,
    require_live: bool = True,
) -> tuple[int, str]:
    """Bind run identity strictly to the slot lease file, never scraped log text."""
    return mode_matrix.exact_lease_identity(
        run_dir, min_start=min_start, require_live=require_live
    )


def verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict[str, Any]:
    """Return verified live lease record including wrapper_pid, emu_pid, and start_token."""
    base_rec = mode_matrix.verify_live_exact_lease(run_dir, start_floor)
    lease_kv = newworld.key_value_file(run_dir.parents[1] / "lease")
    wpid = lease_kv.get("wrapper_pid", "")
    base_rec["wrapper_pid"] = int(wpid) if wpid.isdigit() else None
    base_rec["label"] = lease_kv.get("label", "")
    return base_rec


def terminate_bound_lease_if_unclean(
    exact_lease: dict[str, Any] | None,
    *,
    start_floor: int,
    cleanly_powered_down: bool,
    fallback_rundir: Path | None = None,
) -> None:
    """Ported from run_display_mode_matrix.py: clean up only our bound wrapper_pid/emu_pid."""
    if cleanly_powered_down:
        return
    rundir_str = (
        exact_lease.get("rundir")
        if exact_lease and exact_lease.get("rundir")
        else (str(fallback_rundir) if fallback_rundir is not None else None)
    )
    if not rundir_str:
        return
    lease_file = Path(rundir_str).parents[1] / "lease"
    if not lease_file.is_file():
        return
    lkv = newworld.key_value_file(lease_file)
    if lkv.get("rundir") != rundir_str:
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
    subprocess.run([str(SS_REAP)], capture_output=True, check=False)


def copy_slot_run_artifacts(slot_run_dir: Path | None, dest_dir: Path) -> None:
    """Retain boot.log, launch, prefs, verdict, and lease snapshot into dest_dir."""
    if slot_run_dir is None or not slot_run_dir.is_dir():
        return
    dest_dir.mkdir(parents=True, exist_ok=True)
    for name in ("boot.log", "launch", "prefs", "verdict", "host-conditions"):
        src = slot_run_dir / name
        if src.is_file() and not src.is_symlink():
            shutil.copy2(src, dest_dir / name)
    lease_file = slot_run_dir.parents[1] / "lease"
    if lease_file.is_file():
        lkv = newworld.key_value_file(lease_file)
        if lkv.get("rundir") == str(slot_run_dir):
            shutil.copy2(lease_file, dest_dir / "lease.snapshot")


def compute_binary_identity(binary_path: Path = EMULATOR_BIN) -> dict[str, str]:
    resolved = binary_path.resolve()
    if not resolved.is_file():
        raise FileNotFoundError(f"missing emulator binary at {resolved}")
    proc = subprocess.run(
        [str(BUILD_IDENTITY), str(resolved)],
        capture_output=True,
        text=True,
        check=True,
    )
    bid = proc.stdout.strip().split()[0]
    if not bid.startswith("macho-loaded-v1:"):
        raise FatalHarnessError(f"FATAL-HARNESS: unexpected binary_build_id {bid!r}")
    return {
        "binary_path": str(resolved),
        "binary_build_id": bid,
        "binary_sha256": file_sha256(resolved),
    }


def verify_canonical_fixtures(*, compute_sha256: bool = True) -> dict[str, Any]:
    """Verify both canonical and archive quake3-installed.dsk fixtures remain untouched."""
    report: dict[str, Any] = {}
    for label, path in (
        ("canonical_fixture", CANONICAL_FIXTURE),
        ("archive_2026_12_18_fixture", ARCHIVE_FIXTURE),
    ):
        if not path.is_file():
            raise FileNotFoundError(f"missing required read-only fixture {path}")
        st = path.stat()
        entry: dict[str, Any] = {
            "path": str(path),
            "size": st.st_size,
            "mtime_ns": st.st_mtime_ns,
        }
        if compute_sha256:
            digest = file_sha256(path)
            if digest != EXPECTED_FIXTURE_SHA256:
                raise FatalHarnessError(
                    f"FATAL-HARNESS: {label} ({path}) sha256={digest} != {EXPECTED_FIXTURE_SHA256}"
                )
            entry["sha256"] = digest
            entry["matches_expected"] = True
        report[label] = entry
    return report


def ensure_probes_and_discs(artifacts_root: Path) -> dict[str, Any]:
    """Verify prebuilt Retro68 guest probes and build helper OpenGLStockProbe if needed."""
    required = {
        "ModeQualProbe.bin": MODE_QUAL_PROBE_BIN,
        "QdAccelProbe.bin": QD_ACCEL_PROBE_BIN,
        "DisplayNodeProbe.bin": DISPLAY_NODE_PROBE_BIN,
        "OpenGLTexturedProbe.bin": OPENGL_TEXTURED_PROBE_BIN,
        "Hosted OpenGL Setup.iso": HOSTED_OPENGL_SETUP_ISO,
    }
    missing = [f"{name} ({path})" for name, path in required.items() if not path.is_file()]
    if missing:
        raise FileNotFoundError(
            "missing required guest probe/disc build outputs: " + ", ".join(missing)
        )
    helper_dir = artifacts_root / "helper_probes"
    helper_shas = gl_matrix.build_helper_probes(helper_dir)
    out = {name: {"path": str(p), "sha256": file_sha256(p)} for name, p in required.items()}
    for name, sha in helper_shas.items():
        hp = helper_dir / "bin" / name
        out[name] = {"path": str(hp), "sha256": sha}
    return out


def build_combined_mode_qd_testout_disk(
    work: Path,
    mode_probe_bin: Path,
    qd_probe_bin: Path,
    *,
    init_mode: str = "sheepstation",
    qd_expect_mode: str = "sheepstation_on",
) -> Path:
    """Stage both ModeQualProbe and QdAccelProbe onto one 64 MiB classic HFS TestOut disk."""
    tools = {
        name: shutil.which(name)
        for name in ("hformat", "hmount", "hcopy", "hattrib", "humount")
    }
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")

    work.mkdir(parents=True, exist_ok=True)
    bare = work / "testout.hfs"
    wrapped = work / "testout.dsk"
    wrapped.unlink(missing_ok=True)
    with bare.open("wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    subprocess.run(
        [str(tools["hformat"]), "-f", "-l", "TestOut", str(bare)],
        text=True,
        capture_output=True,
        check=True,
    )
    with bare.open("r+b") as fh:
        fh.write(b"LK")

    init_file = work / "init_cfg.txt"
    init_file.write_text(init_mode + "\n", encoding="ascii")
    qd_expect_file = work / "qd_accel_expect.txt"
    qd_expect_file.write_text(qd_expect_mode + "\n", encoding="ascii")

    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    subprocess.run(
        [str(tools["hmount"]), str(bare)],
        env=env,
        text=True,
        capture_output=True,
        check=True,
    )
    try:
        for cmd in (
            [str(tools["hcopy"]), "-m", str(mode_probe_bin), ":ModeQualProbe"],
            [str(tools["hcopy"]), "-r", str(init_file), ":init_cfg.txt"],
            [str(tools["hcopy"]), "-m", str(qd_probe_bin), ":QdAccelProbe"],
            [str(tools["hcopy"]), "-t", str(qd_expect_file), ":qd_accel_expect.txt"],
            [str(tools["hattrib"]), "-t", "TEXT", "-c", "ttxt", ":qd_accel_expect.txt"],
        ):
            subprocess.run(cmd, env=env, text=True, capture_output=True, check=True)
    finally:
        subprocess.run(
            [str(tools["humount"])], env=env, text=True, capture_output=True, check=False
        )

    subprocess.run(
        [str(SHEEP), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True,
        capture_output=True,
        check=True,
    )
    bare.unlink(missing_ok=True)
    return wrapped


def parse_qd2d_summary(boot_log: str) -> dict[str, Any]:
    """Extract [SHEEPSTATION-QD2D] armed, disarmed, and exit summary receipts."""
    armed = [
        {
            "table": m.group(1),
            "bridge": m.group(2),
            "trigger_cmd": int(m.group(3)),
            "trigger_kind": int(m.group(4)),
            "generation": int(m.group(5)),
            "ops": m.group(6),
            "min_pixels": int(m.group(7)),
            "fallback_test": m.group(8),
        }
        for m in qd_suite.QD2D_ARMED_RE.finditer(boot_log)
    ]
    disarmed = [
        {
            "reason": m.group(1),
            "cmd": int(m.group(2)),
            "generation": int(m.group(3)),
            "disarms": int(m.group(4)),
        }
        for m in qd_suite.QD2D_DISARMED_RE.finditer(boot_log)
    ]
    m = qd_suite.QD2D_SUMMARY_RE.search(boot_log)
    summary = None
    if m is not None:
        summary = {
            "accel": m.group(1),
            "fallback_test": m.group(2),
            "generation": int(m.group(3)),
            "arms": int(m.group(4)),
            "disarms": int(m.group(5)),
            "guest_disarms": int(m.group(6)),
            "restarts": int(m.group(7)),
            "attempts": {
                "total": int(m.group(8)),
                "fillrect": int(m.group(9)),
                "bitblt": int(m.group(10)),
                "other": int(m.group(11)),
            },
            "admitted": {
                "total": int(m.group(12)),
                "fillrect": int(m.group(13)),
                "bitblt": int(m.group(14)),
            },
            "completed": {
                "total": int(m.group(15)),
                "fillrect": int(m.group(16)),
                "bitblt": int(m.group(17)),
            },
            "pixels": {
                "total": int(m.group(18)),
                "fillrect": int(m.group(19)),
                "bitblt": int(m.group(20)),
            },
            "draw_fallbacks": int(m.group(21)),
            "invalid_requests": int(m.group(22)),
            "fallbacks": {
                "inactive": int(m.group(23)),
                "mode": int(m.group(24)),
                "depth": int(m.group(25)),
                "transfer": int(m.group(26)),
                "shape": int(m.group(27)),
                "small": int(m.group(28)),
                "geometry": int(m.group(29)),
                "xlate": int(m.group(30)),
                "forced": int(m.group(31)),
            },
            "sync_host": int(m.group(32)),
            "sync_resident": int(m.group(33)),
            "resident_inactive": int(m.group(34)),
            "line": m.group(0),
        }
    return {"armed": armed, "disarmed": disarmed, "summary": summary}


def format_dserr(dserr: Any) -> dict[str, Any]:
    """Serialize DSErrSummary including sequential distinct [$AF0] sample transitions."""
    transitions = [
        s for i, s in enumerate(dserr.samples) if i == 0 or s != dserr.samples[i - 1]
    ]
    return {
        **dserr.to_dict(),
        "samples_count": len(dserr.samples),
        "transitions": transitions,
    }


def collapse_control_strip_if_overlapping(
    driver: UiDriver, console: Any, scratch_png: Path
) -> dict[str, Any]:
    """Collapse Mac OS 9 Control Strip if expanded inside QdAccelProbe's y<=405 band.

    On fresh native NVRAM (--create) or after resolution transitions through
    smaller modes, Display Manager can leave the floating Control Strip expanded
    around y=389 (overlapping rows 337..339 of QdAccelProbe's 48..560 x 52..392
    window). Clicking its left collapse box at (7, y_top + 11) collapses it to a
    13-px left-edge tab (x=0..12), outside x>=48.
    """
    from PIL import Image

    console.capture(str(scratch_png))
    with Image.open(scratch_png) as raw_im:
        im = raw_im.convert("RGB")
        w, h = im.size
        found_y: int | None = None
        for y_top in range(24, min(410, h - 24)):
            if (
                all(im.getpixel((x, y_top)) == (0, 0, 0) for x in range(0, min(56, w)))
                and all(
                    im.getpixel((x, y_top + 23)) == (0, 0, 0)
                    for x in range(0, min(56, w))
                )
                and all(
                    im.getpixel((0, y)) == (0, 0, 0)
                    for y in range(y_top, y_top + 24)
                )
            ):
                found_y = y_top
                break
    if found_y is None:
        return {"collapsed": False, "y_top": None}

    driver.click_when_converged(7, found_y + 11, settle=0.8)
    time.sleep(0.4)
    console.capture(str(scratch_png))
    return {"collapsed": True, "y_top": found_y, "click": [7, found_y + 11]}


def drive_qd_accel_probe_with_journal_flush(
    guest: GuestSession,
    driver: UiDriver,
    console: Any,
    screenshot_path: Path,
    expected_w: int,
    expected_h: int,
) -> dict[str, Any]:
    """Drive QdAccelProbe g/q handshake; always send 'q' so TestOut flushes even on Fail."""
    cs_info = collapse_control_strip_if_overlapping(
        driver, console, screenshot_path.parent / f".cs-check-{screenshot_path.stem}.png"
    )
    finder.open_path(
        driver,
        ("TestOut",),
        focus_desktop=True,
        timeout=35.0,
        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
    )
    launch_offset = len(guest.log_text())
    for launch_try in range(2):
        try:
            finder.open_app(
                driver,
                "QdAccelProbe",
                parent_title="TestOut",
                window_title="QD Accel Ready",
                timeout=35.0,
            )
            break
        except finder.FinderOpenError:
            if launch_try == 1:
                raise
            driver.key("ret")
            time.sleep(0.5)
            driver.key("esc")
            time.sleep(0.4)

    ready_deadline = time.monotonic() + 15.0
    ready_match = None
    while time.monotonic() < ready_deadline:
        ready_match = qd_suite.QD_ACCEL_READY_RE.search(guest.log_text()[launch_offset:])
        if ready_match is not None:
            break
        time.sleep(0.05)
    if ready_match is None:
        raise RuntimeError("QdAccelProbe did not emit [APP] 'QD Accel Ready' within 15s")
    ready_ticks = int(ready_match.group(1))
    time.sleep(0.15)

    phase_offset = len(guest.log_text())
    done_deadline = time.monotonic() + 40.0
    last_send = 0.0
    done_match = None
    while time.monotonic() < done_deadline:
        slice_text = guest.log_text()[phase_offset:]
        done_match = qd_suite.QD_ACCEL_DONE_RE.search(slice_text)
        if done_match is not None:
            break
        now = time.monotonic()
        if (now - last_send) >= 2.0 and qd_suite.QD_ACCEL_RUNNING_RE.search(slice_text) is None:
            driver.type_text("g", delay=0.02)
            last_send = now
        time.sleep(0.02)
    if done_match is None:
        raise RuntimeError("QdAccelProbe did not emit foreground Done/Fail title within 40s")
    done_title = done_match.group(1)
    done_ticks = int(done_match.group(2))

    console.capture(str(screenshot_path))
    _, cap_size = base._image_sha256(screenshot_path)

    quit_offset = len(guest.log_text())
    quit_deadline = time.monotonic() + 15.0
    last_quit_send = 0.0
    finder_match = None
    while time.monotonic() < quit_deadline:
        finder_match = base.FINDER_RETURN_RE.search(guest.log_text()[quit_offset:])
        if finder_match is not None:
            break
        now = time.monotonic()
        if (now - last_quit_send) >= 2.0:
            driver.type_text("q", delay=0.02)
            last_quit_send = now
        time.sleep(0.05)
    if finder_match is None:
        raise RuntimeError("QdAccelProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {
        "done_title": done_title,
        "capture_size": list(cap_size),
        "expected_size": [expected_w, expected_h],
        "control_strip": cs_info,
        "ready_ticks": ready_ticks,
        "done_ticks": done_ticks,
        "finder_return_ticks": int(finder_match.group(1)),
        "guest_phase_ticks": done_ticks - ready_ticks,
    }


def assert_bit_exact_qd_oracle(parsed_qd: dict[str, Any]) -> None:
    """Assert QdAccelProbe digests match the locked Standard Display oracle."""
    p_dig = parsed_qd.get("pixel_digest") or {}
    o_dig = parsed_qd.get("odd_stride_digest") or {}
    b_dig = parsed_qd.get("offscreen_big32_digest") or {}
    if (
        p_dig.get("rgb24") != EXPECTED_QD_PIXEL_RGB24
        or p_dig.get("raw32") != EXPECTED_QD_PIXEL_RAW32
    ):
        raise RuntimeError(f"QdAccelProbe PIXEL_DIGEST mismatch: {p_dig}")
    if (
        o_dig.get("rgb24") != EXPECTED_QD_ODD_STRIDE
        or o_dig.get("raw32") != EXPECTED_QD_ODD_STRIDE
    ):
        raise RuntimeError(f"QdAccelProbe ODD_STRIDE_DIGEST mismatch: {o_dig}")
    if (
        b_dig.get("rgb24") != EXPECTED_QD_BIG32
        or b_dig.get("raw32") != EXPECTED_QD_BIG32
    ):
        raise RuntimeError(f"QdAccelProbe OFFSCREEN_BIG32_DIGEST mismatch: {b_dig}")


def verify_common_boot_receipts(
    run_dir: Path,
    *,
    expected_build_id: str,
    expect_sheepstation: bool,
    expect_accel: str | None,
    expect_clean_shutdown: bool = True,
    snapshot: Any = None,
) -> dict[str, Any]:
    """Validate ROM v02.28, osVersion=0x0922, OF display identity, DSErrCode, and fastpath."""
    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(encoding="utf-8", errors="replace")
    launch_kv = newworld.key_value_file(run_dir / "launch")
    launch_bid = launch_kv.get("binary_build_id", "")
    if launch_bid != expected_build_id:
        raise FatalHarnessError(
            f"FATAL-HARNESS: launch binary_build_id={launch_bid!r} != {expected_build_id!r}"
        )
    if not mode_matrix.ARCH_V0228_RE.search(boot_log):
        raise RuntimeError(f"missing Coherent Memory rom=v02.28 witness in {boot_log_path}")
    if not mode_matrix.SYSV_0922_RE.search(boot_log):
        raise RuntimeError(f"missing [SYSV] osVersion=0x0922 witness in {boot_log_path}")

    of_m = qd_suite.SHEEPSTATION_OF_RE.search(boot_log)
    if expect_sheepstation:
        if of_m is None:
            raise RuntimeError(f"missing SheepStation,Display OF witness in {boot_log_path}")
        if expect_accel == "on" and (
            of_m.group(1).lower() != "0x0000001b" or of_m.group(2) != "on"
        ):
            raise RuntimeError(f"expected OF features=0x0000001b accel=on, got {of_m.group(0)}")
        if expect_accel == "off" and (
            of_m.group(1).lower() != "0x00000003" or of_m.group(2) != "off"
        ):
            raise RuntimeError(f"expected OF features=0x00000003 accel=off, got {of_m.group(0)}")
    else:
        if of_m is not None or "[SHEEPSTATION-" in boot_log:
            raise RuntimeError(
                f"unexpected [SHEEPSTATION-*] output when disabled in {boot_log_path}"
            )

    dserr = failure_bundle.analyze_dserr(boot_log, snapshot=snapshot)
    if dserr.status != "clean":
        raise RuntimeError(f"DSErrCode [$AF0] not clean in {boot_log_path}: {dserr.to_dict()}")
    if observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest crash signature observed in {boot_log_path}")
    if expect_clean_shutdown and not observe.saw_clean_shutdown(boot_log):
        raise RuntimeError(f"missing authentic Cuda POWERDOWN witness in {boot_log_path}")

    fp_tool = mode_matrix.run_ss_fastpath_tool(boot_log_path)
    if "JIT-FASTPATH LIVE" not in fp_tool["stdout"]:
        raise RuntimeError(f"ss-fastpath.py did not report LIVE in {boot_log_path}: {fp_tool}")

    vm_ev = vm_policy.read(boot_log)
    qd2d = parse_qd2d_summary(boot_log)
    if expect_sheepstation and expect_accel == "on":
        s2d = qd2d["summary"]
        if s2d is None or not qd2d["armed"]:
            raise RuntimeError(f"missing [SHEEPSTATION-QD2D] armed/summary in {boot_log_path}")
        if s2d["invalid_requests"] != 0:
            raise RuntimeError(f"non-zero invalid_requests in {boot_log_path}: {s2d}")

    return {
        "launch_binary_build_id": launch_bid,
        "boot_sig": launch_kv.get("boot_sig"),
        "of_identity_line": of_m.group(0) if of_m else None,
        "vm_policy": vm_ev.to_dict(),
        "dserr": format_dserr(dserr),
        "ss_fastpath": fp_tool["stdout"],
        "fastpath_receipts": fast_path.receipts(boot_log, runner="w3-qualification"),
        "qd2d": qd2d,
    }


def rpc_save_snapshot(
    client: rpc.RpcClient, output_dir: Path, clock_policy_mode: int = 1
) -> dict[str, Any]:
    """Invoke RPC_METHOD_SAVE_SNAPSHOT (65) on a connected C2.0 RPC socket."""
    encoded = str(output_dir).encode("utf-8")
    frame = (
        struct.pack("!2i", rpc.RPC_MESSAGE_START, RPC_METHOD_SAVE_SNAPSHOT)
        + struct.pack("!2i", rpc.RPC_TYPE_STRING, len(encoded))
        + encoded
        + struct.pack("!2i", rpc.RPC_TYPE_INT32, int(clock_policy_mode))
        + struct.pack("!i", rpc.RPC_MESSAGE_END)
    )
    prev_timeout = client._stream.gettimeout()
    client._stream.settimeout(90.0)
    try:
        raw = client._invoke_string_frame(RPC_METHOD_SAVE_SNAPSHOT, frame)
    finally:
        client._stream.settimeout(prev_timeout)
    return json.loads(raw)


def bundle_tree_digests(bundle_dir: Path) -> dict[str, Any]:
    """Record every regular file (sha256 for metadata, stat+header/tail for multi-GB disk)."""
    if not bundle_dir.is_dir():
        raise FileNotFoundError(f"snapshot bundle directory missing: {bundle_dir}")
    entries: dict[str, Any] = {}
    for p in sorted(bundle_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = str(p.relative_to(bundle_dir))
        st = p.stat()
        if st.st_size <= 512 * 1024 * 1024:
            entries[rel] = {
                "size": st.st_size,
                "sha256": file_sha256(p),
            }
        else:
            entries[rel] = {
                "size": st.st_size,
                "ino": st.st_ino,
                "mtime_ns": st.st_mtime_ns,
            }
    if "manifest.json" not in entries or "state.bin" not in entries:
        raise RuntimeError(f"incomplete snapshot bundle at {bundle_dir}: {list(entries)}")
    return entries


# ============================================================================
# Scenario 1: Clean iso-922 Optical Boot/Install -> Installed 9.2.2 Finder
# ============================================================================

def _run_s1_optical_install_leg(
    *,
    accel_mode: str,
    target_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Boot iso-922 optically on newworld-native-product-v0228 and install Mac OS 9.2.2."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    ui_dir = leg_dir / "ui"
    shutil.rmtree(ui_dir, ignore_errors=True)
    ui_dir.mkdir(parents=True, exist_ok=True)

    iso_proc = subprocess.run(
        [str(SHEEP), "resolve", "iso-922"],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    )
    iso_path = Path(iso_proc.stdout.strip()).resolve()
    iso_stat_before = (iso_path.stat().st_size, iso_path.stat().st_mtime_ns)

    preformat.build(
        iso_path,
        target_disk,
        2 * 1024**3,
        force=True,
        name="Macintosh HD",
    )
    apm_before = subprocess.run(
        [str(APM_TOOL), "info", str(target_disk)],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    (leg_dir / "preformatted-target-apm.txt").write_text(apm_before, encoding="utf-8")

    native = native_nvram.launch_inputs("on")
    label = f"w3-s1-install-accel-{accel_mode}"
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": accel_mode,
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_UI_DUMP_DIR": str(ui_dir),
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
        "NS_SDL_HIDE_WINDOW": "1",
        "NS_GUEST_CLOCK_TRACE": "1",
        "NS_TIME_SCALE": "1",
        "NS_CONSOLE_MANAGED": "1",
        "NS_CONSOLE_OWNER_PID": str(os.getpid()),
    }
    cmd = [
        str(SHEEP),
        "boot",
        "--profile",
        PROFILE,
        "--optical",
        str(iso_path),
        "--target",
        str(target_disk),
        "--label",
        label,
        "--timeout",
        "900",
    ]
    for k, v in env_map.items():
        cmd += ["--env", f"{k}={v}"]
    for overlay in native.env:
        cmd += ["--env", overlay]
    cmd += ["--", "--", "--ether", "slirp", "--screen", "win/800/600", *native.trailing]
    cmd = mark_test_boot(cmd)

    start_floor = int(time.time()) - 2
    proc: subprocess.Popen[str] | None = None
    reader: OutputReader | None = None
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    clean_powerdown = False
    copy_metrics: dict[str, Any] = {}
    exit_code: int | None = None

    try:
        proc = subprocess.Popen(
            cmd,
            cwd=REPO,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            pass_fds=native.pass_fds,
            env={**os.environ, "PYTHONUNBUFFERED": "1"},
        )
        reader = OutputReader(proc)
        identity = wait_for_lifecycle_lease(
            proc,
            invocation_start=start_floor,
            expected_binary=Path(expected_bin["binary_path"]),
            expected_label=label,
            timeout=35.0,
        )
        guard = LifecycleLeaseGuard(
            identity,
            proc.pid,
            start_floor,
            Path(expected_bin["binary_path"]),
            label,
        )
        slot_run_dir = identity.run_dir
        exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)

        if not mode_matrix.wait_for_desktop(guard, 180.0):
            raise RuntimeError("optical iso-922 installer boot did not reach Finder [READY]")

        rpc_endpoint = rpc.socket_path_from_log(
            (slot_run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
        )
        if rpc_endpoint is None:
            raise RuntimeError(f"C2.0 RPC endpoint missing in {slot_run_dir / 'boot.log'}")
        rpc_client = rpc.RpcClient.connect(rpc_endpoint, timeout=5.0)
        console = attach_console(
            rpc_client,
            console_transport="shm",
            expected_peer_pid=exact_lease["emu_pid"],
            owns_rpc=True,
        )
        try:
            snap = uidump.snapshot(ui_dir, timeout=10.0)
            uidump.sync_guest_geometry(console, snap)
            # Observe for 8s that preformatted target raises no Initialize/unreadable dialog.
            observe_until = time.monotonic() + 8.0
            while True:
                rendered = snap.render()
                if "Initialize" in rendered or "unreadable" in rendered:
                    raise RuntimeError(
                        f"preformatted target triggered unexpected dialog:\n{rendered}"
                    )
                if time.monotonic() >= observe_until and snap.front_dialog() is None:
                    break
                time.sleep(1.0)
                snap = uidump.snapshot(ui_dir, timeout=5.0)
            console.capture(str(leg_dir / "01-cd-finder-desktop.png"))

            # Ensure CD root window 'Mac OS 9.2.2' is frontmost, then launch 'Mac OS Install'.
            focus_deadline = time.monotonic() + 45.0
            while time.monotonic() < focus_deadline:
                front = snap.front_window()
                if front is not None and front.title == "Mac OS 9.2.2":
                    break
                cd_wins = snap.find(title="Mac OS 9.2.2", visible=True)
                if cd_wins:
                    console.click_when_converged(*cd_wins[0].content_bounds.center)
                time.sleep(1.0)
                snap = uidump.snapshot(ui_dir, timeout=5.0)
            else:
                raise RuntimeError(
                    f"CD window 'Mac OS 9.2.2' did not become frontmost:\n{snap.render()}"
                )

            installer.finder_open_and_wait(
                console,
                ui_dir,
                proc,
                "Mac OS Install",
                window_title="Install Macintosh Software",
            )
            console.capture(str(leg_dir / "02-installer-welcome.png"))

            copy_metrics = installer.drive_installer(
                console,
                ui_dir,
                proc,
                leg_dir,
                timeout=600.0,
                emulator_pid=exact_lease["emu_pid"],
                boot_log=slot_run_dir / "boot.log",
                source_volume_title="Mac OS 9.2.2",
            )
            console.capture(str(leg_dir / "03-post-install-finder.png"))
        finally:
            console.close()

        # Request authentic guest shutdown via SIGUSR1 to the guard-verified emulator PID.
        exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
        boot_log_path = slot_run_dir / "boot.log"
        tail = shutdown_wait.LogTail(boot_log_path)
        guard.action(
            lambda: os.kill(exact_lease["emu_pid"], signal.SIGUSR1),
            allow_clean_exit=True,
        )
        wait_res = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(proc),
            read_log=tail.read,
            policy=shutdown_wait.WaitPolicy.for_base(90.0),
        )
        exit_code = proc.wait(timeout=30.0)
        boot_text = boot_log_path.read_text(encoding="utf-8", errors="replace")
        clean_powerdown = (
            not wait_res.timed_out
            and exit_code == 0
            and _has_powerdown_ack(boot_text)
        )
        if not clean_powerdown:
            raise RuntimeError(
                f"optical installer shutdown failed: exit={exit_code} wait={wait_res.to_dict()}"
            )
    finally:
        copy_slot_run_artifacts(slot_run_dir, leg_dir)
        if proc is not None and proc.poll() is None and exact_lease is None:
            try:
                stop_unbound_relay(proc, None)
            except Exception:
                pass
        terminate_bound_lease_if_unclean(
            exact_lease,
            start_floor=start_floor,
            cleanly_powered_down=clean_powerdown,
            fallback_rundir=slot_run_dir,
        )
        if reader is not None:
            reader.thread.join(timeout=2.0)

    iso_stat_after = (iso_path.stat().st_size, iso_path.stat().st_mtime_ns)
    if iso_stat_after != iso_stat_before:
        raise FatalHarnessError("FATAL-HARNESS: source iso-922 stat changed during install")

    apm_after = subprocess.run(
        [str(APM_TOOL), "info", str(target_disk)],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    (leg_dir / "installed-target-apm.txt").write_text(apm_after, encoding="utf-8")
    if "blessed=" not in apm_after or "blessed=0" in apm_after:
        raise RuntimeError(f"installed target disk was not blessed:\n{apm_after}")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel=accel_mode,
    )
    if accel_mode == "on":
        s2d = common["qd2d"]["summary"]
        if s2d["completed"]["total"] <= 0:
            raise RuntimeError(
                f"expected accelerated 2D QuickDraw draws during Mac OS Install, got {s2d}"
            )

    result = {
        "leg": f"s1_install_boot_{accel_mode}",
        "verdict": "PASS",
        "arm": f"ROM v02.28 x VM off (iso-922 CD) x iso-922 -> 2 GiB HFS+ target (accel={accel_mode})",
        "accel_mode": accel_mode,
        "iso_path": str(iso_path),
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "copy_metrics": copy_metrics,
        "exit_code": exit_code,
        "powerdown": clean_powerdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s1_installed_target_leg(
    *,
    accel_mode: str,
    target_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Boot the freshly installed 9.2.2 target disk ISO-free to Finder and run QdAccelProbe."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    expect_tag = "sheepstation_on" if accel_mode == "on" else "sheepstation_off"
    exchange = qd_suite.build_accel_testout_disk(
        leg_dir,
        QD_ACCEL_PROBE_BIN,
        app_name="QdAccelProbe",
        expect_mode=expect_tag,
    )
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": accel_mode,
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "4",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    focus_metrics: dict[str, Any] = {}
    final_snap: Any = None

    try:
        with GuestSession(
            target_disk,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=None,
            extra_env=env_map,
            native=native_nvram.launch_inputs("on"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=360,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                if not mode_matrix.wait_for_desktop(guest.guard, 180.0):
                    raise RuntimeError("installed 9.2.2 target did not reach Finder [READY]")

                console = guest.attach_console()
                # First boot of a clean 9.2.2 install launches Mac OS Setup Assistant; quit it cleanly.
                installer.quit_first_boot_assistant(
                    console, guest.dump_dir, guest.runner.proc, guest.boot_log
                )
                rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                if rpc_endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing on installed target boot")
                base.ensure_guest_mode(rpc_endpoint, 800, 600)

                mount_deadline = time.monotonic() + 45.0
                while time.monotonic() < mount_deadline:
                    if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                        break
                    time.sleep(0.3)
                else:
                    raise RuntimeError("TestOut classic disk did not mount on installed target")

                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=leg_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                focus_metrics = drive_qd_accel_probe_with_journal_flush(
                    guest,
                    driver,
                    console,
                    leg_dir / "installed-target-qd-accel.png",
                    800,
                    600,
                )
                final_snap = driver.snapshot(timeout=8.0)
                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown and shutdown.get("powerdown") and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

        journal = gl_matrix.read_testout_journal(
            exchange, leg_dir, journal_name="qd_accel_probe.txt"
        )
        if focus_metrics.get("done_title") != "QD Accel Done":
            raise RuntimeError(
                f"Installed-target QdAccelProbe failed ({focus_metrics}):\n{journal}"
            )
        parsed_qd = qd_suite.parse_qd_accel_journal(journal, expected_w=800, expected_h=600)
        assert_bit_exact_qd_oracle(parsed_qd)
    finally:
        exchange.unlink(missing_ok=True)

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"installed target shutdown failed: {shutdown}")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel=accel_mode,
        snapshot=final_snap,
    )
    if not common["vm_policy"].get("vmStarted"):
        raise RuntimeError(
            f"freshly installed 9.2.2 disk should default to VM on (#3451), got {common['vm_policy']}"
        )
    if accel_mode == "on":
        s2d = common["qd2d"]["summary"]
        if s2d["completed"]["fillrect"] <= 0 or s2d["completed"]["bitblt"] <= 0:
            raise RuntimeError(f"expected FillRect + BitBlt completions on installed disk: {s2d}")
    else:
        s2d = common["qd2d"]["summary"]
        if s2d is not None and s2d["completed"]["total"] != 0:
            raise RuntimeError(f"expected 0 accelerated draws when accel=off, got {s2d}")

    result = {
        "leg": f"s1_target_boot_{accel_mode}",
        "verdict": "PASS",
        "arm": f"ROM v02.28 x VM on (guest-controlled, started) x freshly installed 9.2.2 ATA disk (accel={accel_mode})",
        "accel_mode": accel_mode,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "probe_focus": focus_metrics,
        "qd_oracle": parsed_qd,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


# ============================================================================
# Scenario 2: Live Mode/Depth Switch + Reopen Failure Recovery with 2D Accel On
# ============================================================================

def _run_s2_mode_reopen_accel_leg(
    *,
    leg_name: str,
    boot_source: Path,
    guest_vm_mode: str,
    reopen_fail_spec: str,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Exercise live resolution/depth switch + NS_VIDEO_REOPEN_FAIL_TEST + 2D accel invalidation."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    png_dir = leg_dir / "png"
    exchange = build_combined_mode_qd_testout_disk(
        leg_dir / "ex-build",
        MODE_QUAL_PROBE_BIN,
        QD_ACCEL_PROBE_BIN,
        init_mode="sheepstation",
        qd_expect_mode="sheepstation_on",
    )
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        "NS_VIDEO_MODE_LIST": "full",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_VIDEO_REOPEN_FAIL_TEST": reopen_fail_spec,
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm_mode == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None
    transitions: dict[str, Any] = {}
    qd_focus: dict[str, Any] = {}

    try:
        with tempfile.TemporaryDirectory(prefix=f"w3-{leg_name}-") as tmp_dir:
            clone_path = Path(tmp_dir) / "system.dsk"
            with GuestSession(
                boot_source,
                leg_dir / "ui",
                profile=PROFILE,
                clone_dest=clone_path,
                extra_env=env_map,
                native=native_nvram.launch_inputs(
                    "off" if guest_vm_mode == "off-guest" else "on"
                ),
                admission_mode="shared",
                foreground_qualified=True,
                timeout=420,
                emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
            ) as guest:
                if os.path.samefile(clone_path, CANONICAL_FIXTURE):
                    raise FatalHarnessError("FATAL-HARNESS: clone aliases CANONICAL_FIXTURE")
                try:
                    slot_run_dir = guest.lease_identity.run_dir
                    exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                    if not qd_suite.wait_for_desktop_fast_aaud(guest, 150.0):
                        raise RuntimeError(f"Finder [READY] not reached in {leg_name}")

                    mount_deadline = time.monotonic() + 45.0
                    while time.monotonic() < mount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("TestOut classic disk did not mount")

                    console = guest.attach_console()
                    driver = UiDriver(
                        session=guest,
                        console=console,
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=leg_dir,
                        guard_pipeline=guards.GuardPipeline(
                            [guards.DSErrGuard(), guards.DiskRepairGuard()]
                        ),
                    )
                    rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                    if rpc_endpoint is None:
                        raise RuntimeError("C2.0 RPC endpoint missing")

                    with rpc.RpcClient.connect(rpc_endpoint, timeout=5.0) as rpc_client:
                        rpc_client._stream.settimeout(20.0)
                        ev = mode_matrix.launch_probe_interactive(
                            guest, driver, open_testout=True
                        )
                        step = ev["step"]
                        st_boot = mode_matrix.rpc_display_resize(rpc_client, 0, 0, 0, 0)
                        gen_cursor = int(st_boot["modeGeneration"])
                        transitions["boot_state"] = st_boot

                        # 1. Switch to 1024x768x32 and verify modeGeneration advances.
                        sw_1024 = mode_matrix.accept_resize_to(rpc_client, 4, 1024, 768)
                        gen_1024 = int(sw_1024["terminal"]["modeGeneration"])
                        if gen_1024 <= gen_cursor:
                            raise RuntimeError(
                                f"modeGeneration did not bump on 1024x768 switch: {gen_cursor} -> {gen_1024}"
                            )
                        gen_cursor = gen_1024
                        ev = mode_matrix.send_mq_key_and_wait(
                            guest,
                            driver,
                            "r",
                            kind="Ready",
                            prev_step=step,
                            expect_size=(1024, 768, 32),
                        )
                        step = ev["step"]
                        transitions["switch_1024x768x32"] = sw_1024["terminal"]

                        if reopen_fail_spec == "1280x800:once":
                            # 2. Switch depth 32 -> 8 -> 16 -> 32 while 2D accel is armed!
                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "8",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1024, 768, 8),
                            )
                            step = ev["step"]
                            st_8 = mode_matrix.rpc_display_resize(rpc_client, 0, 0, 0, 0)
                            if (
                                int(st_8["appliedBits"]) != 8
                                or int(st_8["appliedRowBytes"]) != 1024
                                or int(st_8["modeGeneration"]) <= gen_cursor
                            ):
                                raise RuntimeError(f"8-bit depth switch bad state: {st_8}")
                            gen_cursor = int(st_8["modeGeneration"])
                            png_8 = mode_matrix.capture_and_verify_pattern_png(
                                driver, png_dir / "1024x768_8bit.png", 1024, 768
                            )

                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "6",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1024, 768, 16),
                            )
                            step = ev["step"]
                            st_16 = mode_matrix.rpc_display_resize(rpc_client, 0, 0, 0, 0)
                            if (
                                int(st_16["appliedBits"]) != 16
                                or int(st_16["appliedRowBytes"]) != 2048
                                or int(st_16["modeGeneration"]) <= gen_cursor
                            ):
                                raise RuntimeError(f"16-bit depth switch bad state: {st_16}")
                            gen_cursor = int(st_16["modeGeneration"])
                            png_16 = mode_matrix.capture_and_verify_pattern_png(
                                driver, png_dir / "1024x768_16bit.png", 1024, 768
                            )

                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "2",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1024, 768, 32),
                            )
                            step = ev["step"]
                            st_32 = mode_matrix.rpc_display_resize(rpc_client, 0, 0, 0, 0)
                            if (
                                int(st_32["appliedBits"]) != 32
                                or int(st_32["appliedRowBytes"]) != 4096
                                or int(st_32["modeGeneration"]) <= gen_cursor
                            ):
                                raise RuntimeError(f"32-bit depth restore bad state: {st_32}")
                            gen_cursor = int(st_32["modeGeneration"])
                            transitions["depth_switches"] = {
                                "8bit": {"state": st_8, "png": png_8},
                                "16bit": {"state": st_16, "png": png_16},
                                "32bit_restored": {"state": st_32},
                            }

                            # 3. Trigger NS_VIDEO_REOPEN_FAIL_TEST=1280x800:once!
                            failed_sw = mode_matrix.accept_resize_to(
                                rpc_client, 4, 1280, 800, expect_refused=True
                            )
                            term = failed_sw["terminal"]
                            os.kill(exact_lease["emu_pid"], 0)
                            if (
                                not term.get("reopenFailed")
                                or not term.get("reopenRecovered")
                                or int(term.get("error", 0)) != -17
                                or (
                                    term.get("appliedWidth"),
                                    term.get("appliedHeight"),
                                    term.get("appliedRowBytes"),
                                )
                                != (1024, 768, 4096)
                            ):
                                raise RuntimeError(f"unexpected single-reopen recovery: {term}")
                            if int(term["modeGeneration"]) <= gen_cursor:
                                raise RuntimeError(
                                    f"modeGeneration did not bump across reopen recovery: "
                                    f"{gen_cursor} -> {term['modeGeneration']}"
                                )
                            gen_cursor = int(term["modeGeneration"])

                            m_rec = mode_matrix.REOPEN_RECOVERY_RE.search(guest.log_text())
                            if (
                                m_rec is None
                                or m_rec.group(1) != "1280x800"
                                or m_rec.group(3) != "prior"
                                or m_rec.group(4) != "1024x768"
                            ):
                                raise RuntimeError(
                                    f"missing [VIDEO-REOPEN-RECOVERY] prior witness: {m_rec}"
                                )

                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "r",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1024, 768, 32),
                            )
                            step = ev["step"]
                            png_rec = mode_matrix.capture_and_verify_pattern_png(
                                driver, png_dir / "1024x768_post_reopen_fail.png", 1024, 768
                            )
                            hits_rec = mode_matrix.verify_cursor_and_four_corner_hits(
                                guest, driver, rpc_client, 1024, 768, 32, step
                            )

                            # 4. Retry 1280x800 now that :once was consumed -> succeeds cleanly.
                            retry_1280 = mode_matrix.accept_resize_to(
                                rpc_client, 4, 1280, 800, expect_refused=False
                            )
                            if int(retry_1280["terminal"]["modeGeneration"]) <= gen_cursor:
                                raise RuntimeError("modeGeneration did not bump on 1280x800 retry")
                            gen_cursor = int(retry_1280["terminal"]["modeGeneration"])
                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "r",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1280, 800, 32),
                            )
                            step = ev["step"]
                            png_1280 = mode_matrix.capture_and_verify_pattern_png(
                                driver, png_dir / "1280x800_retry_ok.png", 1280, 800
                            )
                            hits_1280 = mode_matrix.verify_cursor_and_four_corner_hits(
                                guest, driver, rpc_client, 1280, 800, 32, step
                            )

                            # Return to 1024x768x32 for QdAccelProbe equivalence check.
                            back_1024 = mode_matrix.accept_resize_to(rpc_client, 4, 1024, 768)
                            if int(back_1024["terminal"]["modeGeneration"]) <= gen_cursor:
                                raise RuntimeError("modeGeneration did not bump returning to 1024x768")
                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "r",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(1024, 768, 32),
                            )
                            transitions["reopen_recovery"] = {
                                "failed_switch": term,
                                "recovery_log": m_rec.group(0),
                                "recovered_png": png_rec,
                                "recovered_hits": hits_rec,
                                "retry_1280x800": retry_1280["terminal"],
                                "retry_png": png_1280,
                                "retry_hits": hits_1280,
                                "return_1024x768": back_1024["terminal"],
                            }
                        else:
                            # Double reopen failure (1440x900:twice -> safe_fallback 640x480).
                            failed_sw = mode_matrix.accept_resize_to(
                                rpc_client, 4, 1440, 900, expect_refused=True
                            )
                            term = failed_sw["terminal"]
                            os.kill(exact_lease["emu_pid"], 0)
                            if int(term.get("error", 0)) != -17:
                                raise RuntimeError(
                                    f"expected controlErr (-17) on double reopen fail: {term}"
                                )
                            if int(term["modeGeneration"]) <= gen_cursor:
                                raise RuntimeError(
                                    f"modeGeneration did not bump on safe_fallback: "
                                    f"{gen_cursor} -> {term['modeGeneration']}"
                                )
                            m_rec = mode_matrix.REOPEN_RECOVERY_RE.search(guest.log_text())
                            if (
                                m_rec is None
                                or m_rec.group(1) != "1440x900"
                                or m_rec.group(3) != "safe_fallback"
                                or m_rec.group(4) != "640x480"
                            ):
                                raise RuntimeError(
                                    f"missing [VIDEO-REOPEN-RECOVERY] safe_fallback witness: {m_rec}"
                                )
                            active_w = int(term.get("appliedWidth") or 1024)
                            active_h = int(term.get("appliedHeight") or 768)
                            ev = mode_matrix.send_mq_key_and_wait(
                                guest,
                                driver,
                                "r",
                                kind="Ready",
                                prev_step=step,
                                expect_size=(active_w, active_h, 32),
                            )
                            step = ev["step"]
                            png_fb = mode_matrix.capture_and_verify_pattern_png(
                                driver,
                                png_dir / f"{active_w}x{active_h}_post_safe_fallback.png",
                                active_w,
                                active_h,
                            )
                            hits_fb = mode_matrix.verify_cursor_and_four_corner_hits(
                                guest, driver, rpc_client, active_w, active_h, 32, step
                            )
                            if (active_w, active_h) != (1024, 768):
                                mode_matrix.accept_resize_to(rpc_client, 4, 1024, 768)
                            transitions["reopen_recovery"] = {
                                "double_fail_terminal": term,
                                "recovery_log": m_rec.group(0),
                                "fallback_png": png_fb,
                                "fallback_hits": hits_fb,
                            }

                        mode_matrix.quit_probe_to_finder(guest, driver)

                    # Re-attach console after geometry changes so QdAccelProbe screenshot matches 1024x768.
                    console = guest.reconnect_console()
                    driver = UiDriver(
                        session=guest,
                        console=console,
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=leg_dir,
                        guard_pipeline=guards.GuardPipeline(
                            [guards.DSErrGuard(), guards.DiskRepairGuard()]
                        ),
                    )
                    qd_focus = drive_qd_accel_probe_with_journal_flush(
                        guest,
                        driver,
                        console,
                        leg_dir / "post-reopen-qd-accel.png",
                        1024,
                        768,
                    )
                    final_snap = driver.snapshot(timeout=8.0)
                    exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                    shutdown = guest.shutdown(timeout=90.0)
                finally:
                    copy_slot_run_artifacts(slot_run_dir, leg_dir)
                    terminate_bound_lease_if_unclean(
                        exact_lease,
                        start_floor=start_floor,
                        cleanly_powered_down=bool(
                            shutdown
                            and shutdown.get("powerdown")
                            and shutdown.get("exit_code") == 0
                        ),
                        fallback_rundir=slot_run_dir,
                    )

        mq_journal = mode_matrix.read_testout_file(exchange, leg_dir, "journal_mq.txt")
        (leg_dir / "journal_mq.txt").write_text(mq_journal, encoding="utf-8")
        mq_summary = mode_matrix.validate_probe_journal(mq_journal)

        qd_journal = mode_matrix.read_testout_file(exchange, leg_dir, "qd_accel_probe.txt")
        (leg_dir / "qd_accel_probe.txt").write_text(qd_journal, encoding="utf-8")
        if qd_focus.get("done_title") != "QD Accel Done":
            raise RuntimeError(
                f"QdAccelProbe reported {qd_focus.get('done_title')!r}; journal:\n{qd_journal}"
            )
        if tuple(qd_focus.get("capture_size", ())) != (1024, 768):
            raise RuntimeError(f"VNC size mismatch in {qd_focus}")
        parsed_qd = qd_suite.parse_qd_accel_journal(
            qd_journal, expected_w=1024, expected_h=768
        )
        assert_bit_exact_qd_oracle(parsed_qd)
    finally:
        exchange.unlink(missing_ok=True)
        shutil.rmtree(leg_dir / "ex-build", ignore_errors=True)

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"{leg_name} shutdown failed: {shutdown}")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel="on",
        snapshot=final_snap,
    )
    vm_started = bool(common["vm_policy"].get("vmStarted"))
    if guest_vm_mode == "on" and not vm_started:
        raise RuntimeError(f"expected VM on in {leg_name}, got {common['vm_policy']}")
    if guest_vm_mode == "off-guest" and vm_started:
        raise RuntimeError(f"expected VM off-guest in {leg_name}, got {common['vm_policy']}")

    s2d = common["qd2d"]["summary"]
    if (
        s2d["completed"]["total"] < 600
        or s2d["invalid_requests"] != 0
        or s2d["draw_fallbacks"] != 0
    ):
        raise RuntimeError(f"unexpected [SHEEPSTATION-QD2D] summary in {leg_name}: {s2d}")
    if reopen_fail_spec == "1280x800:once" and (
        s2d["fallbacks"]["mode"] + s2d["fallbacks"]["depth"]
    ) <= 0:
        raise RuntimeError(
            f"expected non-32-bit mode/depth rejections during 8/16-bit depth switches: {s2d}"
        )

    vm_arm_desc = (
        "VM on (guest-controlled, started)"
        if guest_vm_mode == "on"
        else "VM off (guest-controlled, saved Memory Off)"
    )
    result = {
        "leg": leg_name,
        "verdict": "PASS",
        "arm": f"ROM v02.28 x {vm_arm_desc} x private quake3-installed.dsk clone",
        "reopen_fail_spec": reopen_fail_spec,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "transitions": transitions,
        "mode_qual_summary": mq_summary,
        "qd_probe_focus": qd_focus,
        "qd_oracle": parsed_qd,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


# ============================================================================
# Scenario 3: Authentic Finder Special -> Restart (Same emu_pid) + Cuda POWERDOWN
# ============================================================================

def _run_s3_restart_accel_leg(
    *,
    leg_name: str,
    boot_source: Path,
    guest_vm_mode: str,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Run Gen-1 QdAccelProbe -> Finder Special -> Restart (same PID) -> Gen-2 QdAccelProbe."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    exchange = qd_suite.build_accel_testout_disk(
        leg_dir,
        QD_ACCEL_PROBE_BIN,
        app_name="QdAccelProbe",
        expect_mode="sheepstation_on",
    )
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm_mode == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None
    restart_details: dict[str, Any] = {}

    try:
        with tempfile.TemporaryDirectory(prefix=f"w3-{leg_name}-") as tmp_dir:
            clone_path = Path(tmp_dir) / "system.dsk"
            with GuestSession(
                boot_source,
                leg_dir / "ui",
                profile=PROFILE,
                clone_dest=clone_path,
                extra_env=env_map,
                native=native_nvram.launch_inputs(
                    "off" if guest_vm_mode == "off-guest" else "on"
                ),
                admission_mode="shared",
                foreground_qualified=True,
                timeout=450,
                emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
            ) as guest:
                try:
                    slot_run_dir = guest.lease_identity.run_dir
                    exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                    if not qd_suite.wait_for_desktop_fast_aaud(guest, 150.0):
                        raise RuntimeError(f"Gen-1 Finder [READY] not reached in {leg_name}")

                    rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                    if rpc_endpoint is None:
                        raise RuntimeError("Gen-1 RPC endpoint missing")
                    gen1_mode = base.ensure_guest_mode(rpc_endpoint, 800, 600)
                    with rpc.RpcClient.connect(rpc_endpoint, timeout=5.0) as rc1:
                        st_gen1 = mode_matrix.rpc_display_resize(rc1, 0, 0, 0, 0)
                    gen1_mode_gen = int(st_gen1["modeGeneration"])

                    mount_deadline = time.monotonic() + 45.0
                    while time.monotonic() < mount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("Gen-1 TestOut disk did not mount")

                    console = guest.attach_console()
                    driver = UiDriver(
                        session=guest,
                        console=console,
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=leg_dir,
                        guard_pipeline=guards.GuardPipeline(
                            [guards.DSErrGuard(), guards.DiskRepairGuard()]
                        ),
                    )

                    focus_gen1 = drive_qd_accel_probe_with_journal_flush(
                        guest, driver, console, leg_dir / "qd-accel-gen1.png", 800, 600
                    )
                    if focus_gen1.get("done_title") != "QD Accel Done":
                        raise RuntimeError(f"Gen-1 QdAccelProbe failed: {focus_gen1}")
                    snap_finder = driver.wait_for(
                        finder.is_finder_owner, step="finder-before-restart", timeout=25.0
                    )
                    gen2_log_mark = len(guest.log_text())
                    hilite.finder_shutdown_select(
                        console,
                        item_y=hilite.special_item_y(snap_finder, ("Restart",)),
                        confirm=lambda: "[CUDA] authentic guest RESET acknowledged"
                        in guest.current_log_slice(),
                        timeout=35,
                    )
                    restart_epoch = guest.await_same_pid_restart(
                        ready_timeout=190.0 if guest_vm_mode == "on" else 120.0
                    )
                    time.sleep(3.0)

                    lease_after = verify_live_exact_lease(slot_run_dir, start_floor)
                    if (
                        lease_after["emu_pid"] != exact_lease["emu_pid"]
                        or lease_after["start_token"] != exact_lease["start_token"]
                    ):
                        raise FatalHarnessError(
                            f"FATAL-HARNESS: Restart changed lease identity: "
                            f"{exact_lease} -> {lease_after}"
                        )

                    remount_deadline = time.monotonic() + 45.0
                    while time.monotonic() < remount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text()[gen2_log_mark:]:
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("Gen-2 TestOut disk did not remount after Restart")

                    endpoint_gen2 = rpc.socket_path_from_log(guest.log_text())
                    if endpoint_gen2 is None:
                        raise RuntimeError("Gen-2 RPC endpoint missing")
                    gen2_mode = base.ensure_guest_mode(endpoint_gen2, 800, 600)
                    with rpc.RpcClient.connect(endpoint_gen2, timeout=5.0) as rc2:
                        st_gen2 = mode_matrix.rpc_display_resize(rc2, 0, 0, 0, 0)
                    gen2_mode_gen = int(st_gen2["modeGeneration"])
                    if gen2_mode_gen <= gen1_mode_gen:
                        raise RuntimeError(
                            f"modeGeneration did not bump across Restart: "
                            f"{gen1_mode_gen} -> {gen2_mode_gen}"
                        )

                    focus_gen2 = drive_qd_accel_probe_with_journal_flush(
                        guest, driver, console, leg_dir / "qd-accel-gen2.png", 800, 600
                    )
                    final_snap = driver.snapshot(timeout=8.0)
                    restart_details = {
                        "epoch": restart_epoch.epoch,
                        "same_emu_pid": True,
                        "emu_pid": exact_lease["emu_pid"],
                        "gen1_mode_setup": gen1_mode,
                        "gen2_mode_setup": gen2_mode,
                        "gen1_mode_generation": gen1_mode_gen,
                        "gen2_mode_generation": gen2_mode_gen,
                        "focus_gen1": focus_gen1,
                        "focus_gen2": focus_gen2,
                    }

                    exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                    shutdown = guest.shutdown(timeout=90.0)
                finally:
                    copy_slot_run_artifacts(slot_run_dir, leg_dir)
                    terminate_bound_lease_if_unclean(
                        exact_lease,
                        start_floor=start_floor,
                        cleanly_powered_down=bool(
                            shutdown
                            and shutdown.get("powerdown")
                            and shutdown.get("exit_code") == 0
                        ),
                        fallback_rundir=slot_run_dir,
                    )

        journal = gl_matrix.read_testout_journal(
            exchange, leg_dir, journal_name="qd_accel_probe.txt"
        )
        if restart_details.get("focus_gen2", {}).get("done_title") != "QD Accel Done":
            raise RuntimeError(
                f"Gen-2 QdAccelProbe failed ({restart_details.get('focus_gen2')}):\n{journal}"
            )
        parsed_qd = qd_suite.parse_qd_accel_journal(journal, expected_w=800, expected_h=600)
        assert_bit_exact_qd_oracle(parsed_qd)
    finally:
        exchange.unlink(missing_ok=True)

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"{leg_name} shutdown failed: {shutdown}")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel="on",
        snapshot=final_snap,
    )
    qd2d = common["qd2d"]
    s2d = qd2d["summary"]
    if (
        s2d["generation"] != 2
        or s2d["arms"] < 2
        or s2d["disarms"] < 1
        or s2d["restarts"] != 1
        or s2d["invalid_requests"] != 0
        or not any(d["reason"] == "same_pid_restart" for d in qd2d["disarmed"])
        or not any(a["generation"] == 1 for a in qd2d["armed"])
        or not any(a["generation"] == 2 for a in qd2d["armed"])
    ):
        raise RuntimeError(
            f"expected Gen-1 arm -> same_pid_restart disarm -> Gen-2 re-arm, got: {qd2d}"
        )

    vm_arm_desc = (
        "VM on (guest-controlled, started)"
        if guest_vm_mode == "on"
        else "VM off (guest-controlled, saved Memory Off)"
    )
    result = {
        "leg": leg_name,
        "verdict": "PASS",
        "arm": f"ROM v02.28 x {vm_arm_desc} x private quake3-installed.dsk clone",
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "restart": restart_details,
        "qd_oracle_gen2": parsed_qd,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


# ============================================================================
# Scenario 4: Saved-Session Create/Resume + Non-Destructive Refusals
# ============================================================================

def _run_s4_capture_snapshot_leg(
    *,
    adapter: str,
    capture_accel: str = "on",
    bundle_dir: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Capture a live saved session on SheepStation Display (ACCEL=on/off) or Standard Display."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(bundle_dir, ignore_errors=True)
    bundle_dir.parent.mkdir(parents=True, exist_ok=True)

    sheepstation = adapter == "sheepstation"
    eff_accel = capture_accel if sheepstation else "off"
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1" if sheepstation else "0",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": eff_accel,
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    save_reply: dict[str, Any] = {}

    with tempfile.TemporaryDirectory(prefix=f"w3-s4-cap-{adapter}-") as tmp_dir:
        clone_path = Path(tmp_dir) / "system.dsk"
        with GuestSession(
            CANONICAL_FIXTURE,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_path,
            extra_env=env_map,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                if not mode_matrix.wait_for_desktop(guest.guard, 150.0):
                    raise RuntimeError(f"Finder [READY] not reached in s4 capture ({adapter})")

                rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                if rpc_endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing")
                base.ensure_guest_mode(rpc_endpoint, 800, 600)
                time.sleep(2.0)

                with rpc.RpcClient.connect(rpc_endpoint, timeout=5.0) as client:
                    save_reply = rpc_save_snapshot(client, bundle_dir, clock_policy_mode=1)
                if not save_reply.get("ok"):
                    raise RuntimeError(f"RPC_METHOD_SAVE_SNAPSHOT failed: {save_reply}")

                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown
                        and shutdown.get("powerdown")
                        and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"s4 capture ({adapter}) shutdown failed: {shutdown}")

    manifest = json.loads((bundle_dir / "manifest.json").read_text(encoding="utf-8"))
    if sheepstation:
        if (
            manifest.get("graphics_adapter") != "sheepstation"
            or manifest.get("graphics_capability_version") != 1
        ):
            raise RuntimeError(
                f"expected manifest graphics_adapter='sheepstation' cap=1, got {manifest}"
            )
    else:
        if "graphics_adapter" in manifest or "graphics_capability_version" in manifest:
            raise RuntimeError(
                f"expected legacy-compatible v1 manifest on Standard Display, got {manifest}"
            )

    digests = bundle_tree_digests(bundle_dir)
    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=sheepstation,
        expect_accel=eff_accel if sheepstation else None,
    )
    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    save_m = SNAPSHOT_SAVE_OK_RE.search(boot_log)
    if save_m is None:
        raise RuntimeError("missing [SNAPSHOT-SAVE] status=ok in boot.log")

    leg_label = (
        f"s4_capture_{adapter}_accel_{eff_accel}"
        if sheepstation
        else f"s4_capture_{adapter}"
    )
    result = {
        "leg": leg_label,
        "verdict": "PASS",
        "arm": f"ROM v02.28 x VM on (guest-controlled, started) x private quake3-installed.dsk clone ({adapter}, accel={eff_accel})",
        "adapter": adapter,
        "capture_accel": eff_accel,
        "bundle_dir": str(bundle_dir),
        "save_reply": save_reply,
        "save_log_line": save_m.group(0),
        "manifest_graphics_adapter": manifest.get("graphics_adapter"),
        "manifest_graphics_capability_version": manifest.get("graphics_capability_version"),
        "bundle_digests": digests,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s4_refuse_save_hosted_opengl_leg(
    *,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Prove RPC_METHOD_SAVE_SNAPSHOT refuses cleanly when Hosted OpenGL is active."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    target_bundle = leg_dir / "should-not-be-created"
    shutil.rmtree(target_bundle, ignore_errors=True)

    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        "NS_OPENGL_SPIKE": "1",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    save_reply: dict[str, Any] = {}

    with tempfile.TemporaryDirectory(prefix="w3-s4-refuse-save-gl-") as tmp_dir:
        clone_path = Path(tmp_dir) / "system.dsk"
        with GuestSession(
            CANONICAL_FIXTURE,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_path,
            extra_env=env_map,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=280,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                if not mode_matrix.wait_for_desktop(guest.guard, 150.0):
                    raise RuntimeError("Finder [READY] not reached in s4_refuse_save_hosted_opengl")

                rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                if rpc_endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing")
                with rpc.RpcClient.connect(rpc_endpoint, timeout=5.0) as client:
                    save_reply = rpc_save_snapshot(client, target_bundle, clock_policy_mode=1)

                if save_reply.get("ok") is not False or "Hosted OpenGL" not in str(
                    save_reply.get("error", "")
                ):
                    raise RuntimeError(
                        f"expected Hosted OpenGL save refusal, got: {save_reply}"
                    )
                if target_bundle.exists():
                    raise RuntimeError(
                        f"refused snapshot save still created output dir: {target_bundle}"
                    )

                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown
                        and shutdown.get("powerdown")
                        and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    ref_m = SNAPSHOT_SAVE_REFUSED_RE.search(boot_log)
    if ref_m is None or "Hosted OpenGL" not in ref_m.group(1):
        raise RuntimeError("missing [SNAPSHOT-SAVE] status=refused Hosted OpenGL log witness")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel="on",
    )
    result = {
        "leg": "s4_refuse_save_hosted_opengl",
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x private quake3-installed.dsk clone (NS_OPENGL_SPIKE=1)",
        "save_reply": save_reply,
        "refused_log_line": ref_m.group(0),
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _prepare_writable_snapshot_disk(bundle_dir: Path, work_dir: Path) -> Path:
    src = bundle_dir / "disks" / "ata0.img"
    copied = copy_pristine(src, work_dir)
    dst = work_dir / "system.dsk"
    if copied != dst:
        copied.rename(dst)
    dst.chmod(stat.S_IRUSR | stat.S_IWUSR)
    return dst


def _run_s4_restore_refusal_case(
    *,
    case_name: str,
    bundle_dir: Path,
    digests_before: dict[str, Any],
    runtime_adapter: str,
    hosted_opengl: bool,
    expected_reason_substr: str,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Run --restore-snapshot under an incompatible adapter or Hosted OpenGL and verify preservation."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    retain_dir = leg_dir / "retained"
    shutil.rmtree(retain_dir, ignore_errors=True)
    retain_dir.mkdir(parents=True, exist_ok=True)

    if runtime_adapter == "rage128":
        adapter_env: dict[str, str] = {"NS_M18_DEV_ATI": "1"}
    elif runtime_adapter == "sheepstation":
        adapter_env = {
            **mode_matrix.STANDARD_DISPLAY_ENV,
            "NS_SHEEPSTATION_DISPLAY": "1",
            "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        }
    elif runtime_adapter == "default":
        adapter_env = {
            **mode_matrix.STANDARD_DISPLAY_ENV,
            "NS_SHEEPSTATION_DISPLAY": "0",
            "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        }
    else:
        raise ValueError(f"unknown runtime_adapter {runtime_adapter!r}")

    extra_env = {
        **adapter_env,
        "NS_RESTORE_SNAPSHOT": str(bundle_dir),
        "NS_OPENGL_SPIKE": "1" if hosted_opengl else "0",
        "NS_UI_AUTH": "1",
        "NS_TERM_DUMP": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    with tempfile.TemporaryDirectory(prefix=f"w3-{case_name}-") as tmp_dir:
        clone_path = _prepare_writable_snapshot_disk(bundle_dir, Path(tmp_dir))
        cmd = [
            str(SHEEP),
            "boot",
            "--profile",
            PROFILE,
            "--system",
            str(clone_path),
            "--label",
            case_name,
            "--timeout",
            "45",
        ]
        for k, v in extra_env.items():
            cmd += ["--env", f"{k}={v}"]
        cmd += [
            "--",
            "--",
            "--ether",
            "slirp",
            "--screen",
            "win/800/600",
            "--restore-snapshot",
            str(bundle_dir),
        ]
        cmd = mark_test_boot(cmd)
        proc = subprocess.run(
            cmd,
            cwd=REPO,
            capture_output=True,
            text=True,
            timeout=120,
            env={**os.environ, "SS_RUN_RETAIN_DIR": str(retain_dir)},
        )

    wrapper_out = (proc.stdout or "") + "\n" + (proc.stderr or "")
    (leg_dir / "wrapper.log").write_text(wrapper_out, encoding="utf-8")
    retained_subdirs = sorted(p for p in retain_dir.iterdir() if p.is_dir())
    if len(retained_subdirs) != 1:
        raise RuntimeError(
            f"expected 1 retained run dir in {retain_dir}, got {retained_subdirs}"
        )
    retained_run = retained_subdirs[0]
    launch_kv = newworld.key_value_file(retained_run / "launch")
    if launch_kv.get("binary_build_id") != expected_bin["binary_build_id"]:
        raise FatalHarnessError(
            f"FATAL-HARNESS: refusal launch binary_build_id mismatch in {case_name}"
        )
    boot_log_text = (retained_run / "boot.log").read_text(encoding="utf-8", errors="replace")
    (leg_dir / "boot.log").write_text(boot_log_text, encoding="utf-8")

    refused_reasons = SNAPSHOT_RESTORE_REFUSED_RE.findall(boot_log_text)
    if proc.returncode == 0 or not refused_reasons:
        raise RuntimeError(
            f"expected non-zero refusal exit in {case_name}, got rc={proc.returncode} "
            f"reasons={refused_reasons}"
        )
    if not any(expected_reason_substr.lower() in r.lower() for r in refused_reasons):
        raise RuntimeError(
            f"expected refusal matching {expected_reason_substr!r} in {case_name}, "
            f"got {refused_reasons}"
        )

    digests_after = bundle_tree_digests(bundle_dir)
    if digests_after != digests_before:
        raise RuntimeError(
            f"saved snapshot bundle mutated or deleted during {case_name}!\n"
            f"before={digests_before}\nafter={digests_after}"
        )

    result = {
        "leg": case_name,
        "verdict": "PASS",
        "arm": f"ROM v02.28 x snapshot-restore-preflight x {bundle_dir.name} -> runtime={runtime_adapter} (hosted_opengl={hosted_opengl})",
        "runtime_adapter": runtime_adapter,
        "hosted_opengl": hosted_opengl,
        "exit_code": proc.returncode,
        "retained_run": str(retained_run),
        "launch_binary_build_id": launch_kv.get("binary_build_id"),
        "refused_reasons": refused_reasons,
        "bundle_preserved": True,
        "manifest_sha256_before": digests_before["manifest.json"]["sha256"],
        "manifest_sha256_after": digests_after["manifest.json"]["sha256"],
        **expected_bin,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _verify_nonblank_png(png_path: Path, expected_w: int, expected_h: int) -> dict[str, Any]:
    from PIL import Image

    sha, size = base._image_sha256(png_path)
    if size != (expected_w, expected_h):
        raise RuntimeError(f"{png_path.name} size {size} != ({expected_w}, {expected_h})")
    with Image.open(png_path) as raw_im:
        im = raw_im.convert("RGB")
        sampled = {
            im.getpixel((x, y))
            for y in range(24, expected_h, 32)
            for x in range(24, expected_w, 32)
        }
    if len(sampled) < 8:
        raise RuntimeError(
            f"{png_path.name} appears blank/uniform (only {len(sampled)} distinct sampled colors)"
        )
    return {
        "path": str(png_path),
        "sha256": sha,
        "size": list(size),
        "distinct_sampled_colors": len(sampled),
    }


def _run_s4_resume_sheepstation_leg(
    *,
    resume_accel: str,
    captured_with_accel: bool = True,
    bundle_dir: Path,
    digests_before: dict[str, Any],
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Resume a preserved SheepStation Display snapshot under ACCEL=on or ACCEL=off."""
    if resume_accel not in ("on", "off"):
        raise ValueError(f"unexpected resume_accel={resume_accel!r}")
    cap_tag = "accel_on" if captured_with_accel else "accel_off"
    leg_name = f"s4_resume_sheepstation_from_{cap_tag}_with_accel_{resume_accel}"
    leg_dir.mkdir(parents=True, exist_ok=True)
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_RESTORE_SNAPSHOT": str(bundle_dir),
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": resume_accel,
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None
    status_reply: dict[str, Any] | None = None
    front_titles: list[str | None] = []
    visual_checks: dict[str, Any] = {}

    with tempfile.TemporaryDirectory(prefix=f"w3-s4-resume-ss-{resume_accel}-") as tmp_dir:
        clone_path = _prepare_writable_snapshot_disk(bundle_dir, Path(tmp_dir))
        with GuestSession(
            clone_path,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=None,
            extra_env=env_map,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=260,
            emulator_args=(
                "--ether",
                "slirp",
                "--screen",
                "win/800/600",
                "--restore-snapshot",
                str(bundle_dir),
            ),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)

                deadline = time.monotonic() + 75.0
                while time.monotonic() < deadline:
                    log_now = guest.log_text()
                    endpoint = rpc.socket_path_from_log(log_now)
                    if SNAPSHOT_RESTORE_OK_RE.search(log_now) and endpoint is not None:
                        try:
                            with rpc.RpcClient.connect(endpoint, timeout=3.0) as client:
                                status_reply = json.loads(
                                    client.invoke_get_string(RPC_METHOD_GET_SNAPSHOT_STATUS)
                                )
                                if status_reply.get("restore_completed"):
                                    break
                        except Exception:
                            pass
                    time.sleep(0.5)
                if not status_reply or not status_reply.get("restore_completed"):
                    raise RuntimeError(
                        f"snapshot resume did not reach restore_completed: {status_reply}"
                    )

                time.sleep(3.0)
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=leg_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    ("untitled", "Quake 3 Demo"),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                snap1 = driver.snapshot(timeout=10.0)
                front_titles.append(snap1.front_window().title if snap1.front_window() else None)
                png1 = leg_dir / f"post-resume-quake3-accel-{resume_accel}.png"
                console.capture(str(png1))
                visual_checks["quake3_folder"] = _verify_nonblank_png(png1, 800, 600)
                finder.close_to_desktop(driver, timeout=25.0)

                finder.open_path(
                    driver,
                    ("untitled", "System Folder", "Control Panels"),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                snap2 = driver.snapshot(timeout=10.0)
                front_titles.append(snap2.front_window().title if snap2.front_window() else None)
                png2 = leg_dir / f"post-resume-control-panels-accel-{resume_accel}.png"
                console.capture(str(png2))
                visual_checks["control_panels"] = _verify_nonblank_png(png2, 800, 600)
                finder.close_to_desktop(driver, timeout=25.0)
                final_snap = driver.snapshot(timeout=8.0)

                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown
                        and shutdown.get("powerdown")
                        and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"{leg_name} shutdown failed: {shutdown}")

    digests_after = bundle_tree_digests(bundle_dir)
    if digests_after != digests_before:
        raise RuntimeError(f"snapshot bundle mutated during {leg_name}")

    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    ok_m = SNAPSHOT_RESTORE_OK_RE.search(boot_log)
    if ok_m is None:
        raise RuntimeError(f"missing [SNAPSHOT-RESTORE] status=ok in {leg_name} boot.log")
    if "[ILLEGAL-OPCODE] hit #" in boot_log:
        raise RuntimeError(f"unexpected [ILLEGAL-OPCODE] hit in {leg_name} boot.log")

    launch_kv = newworld.key_value_file(leg_dir / "launch")
    if launch_kv.get("binary_build_id") != expected_bin["binary_build_id"]:
        raise FatalHarnessError("FATAL-HARNESS: resume launch binary_build_id mismatch")
    dserr = failure_bundle.analyze_dserr(boot_log, snapshot=final_snap)
    if (
        dserr.status != "clean"
        or observe.saw_guest_crash(boot_log)
        or not observe.saw_clean_shutdown(boot_log)
    ):
        raise RuntimeError(f"post-resume guest health/DSErr failed: {dserr.to_dict()}")
    fp_tool = mode_matrix.run_ss_fastpath_tool(leg_dir / "boot.log")
    if "JIT-FASTPATH LIVE" not in fp_tool["stdout"]:
        raise RuntimeError(f"post-resume ss-fastpath.py not LIVE: {fp_tool}")

    qd2d = parse_qd2d_summary(boot_log)
    s2d = qd2d["summary"]
    if s2d is None:
        raise RuntimeError(f"missing [SHEEPSTATION-QD2D] summary in {leg_name}")
    if s2d["invalid_requests"] != 0:
        raise RuntimeError(f"non-zero invalid_requests in {leg_name}: {s2d}")
    if resume_accel == "on":
        if (
            s2d["accel"] != "on"
            or s2d["arms"] < 1
            or s2d["draw_fallbacks"] != 0
            or (captured_with_accel and s2d["completed"]["total"] <= 0)
            or (not captured_with_accel and s2d["completed"]["total"] <= 0 and s2d["resident_inactive"] <= 0)
        ):
            raise RuntimeError(
                f"expected active post-restore host 2D draws on ACCEL=on, got: {s2d}"
            )
        post_restore_qd_path = (
            "host_accelerated"
            if s2d["completed"]["total"] > 0
            else "resident_fast_decline_stock_qd"
        )
    else:
        if (
            s2d["accel"] != "off"
            or s2d["arms"] != 0
            or s2d["completed"]["total"] != 0
        ):
            raise RuntimeError(
                f"expected arms=0 and completed=0 on ACCEL=off restore, got: {s2d}"
            )
        if captured_with_accel and s2d["resident_inactive"] <= 0:
            raise RuntimeError(
                f"expected resident_inactive>0 fast-decline on ACCEL=off restore of ACCEL=on snapshot, got: {s2d}"
            )
        if not captured_with_accel and s2d["resident_inactive"] != 0:
            raise RuntimeError(
                f"expected resident_inactive=0 on ACCEL=off restore of ACCEL=off snapshot, got: {s2d}"
            )
        post_restore_qd_path = (
            "resident_fast_decline_stock_qd"
            if captured_with_accel
            else "stock_qd_unregistered"
        )

    result = {
        "leg": leg_name,
        "verdict": "PASS",
        "arm": f"ROM v02.28 x VM on (resumed {cap_tag} saved session under ACCEL={resume_accel}) x {bundle_dir.name} CoW clone",
        "captured_with_accel": captured_with_accel,
        "resume_accel": resume_accel,
        "post_restore_qd_path": post_restore_qd_path,
        "bundle_dir": str(bundle_dir),
        "restore_ok_line": ok_m.group(0),
        "rpc_snapshot_status": status_reply,
        "post_resume_front_windows": front_titles,
        "visual_checks": visual_checks,
        "bundle_preserved": True,
        "manifest_sha256": digests_after["manifest.json"]["sha256"],
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "dserr": format_dserr(dserr),
        "ss_fastpath": fp_tool["stdout"],
        "qd2d": qd2d,
        "shutdown": shutdown,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


# ============================================================================
# Scenario 5: Hosted OpenGL -> Restore Apple OpenGL -> Shutdown -> Rollback
# ============================================================================

def _run_s5_disc_exchange_leg(
    *,
    leg_name: str,
    action: str,
    persistent_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Run Install Hosted OpenGL or Restore Apple OpenGL on persistent_disk with 2D accel on."""
    app_name, expected_phrase = {
        "install": ("Install Hosted OpenGL", "Hosted OpenGL has been prepared."),
        "restore": ("Restore Apple OpenGL", "Apple OpenGL is active on disk."),
    }[action]
    leg_dir.mkdir(parents=True, exist_ok=True)
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_ATAPI_DEVICE": "1",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None
    dialog_detail = ""

    with GuestSession(
        persistent_disk,
        leg_dir / "ui",
        profile=PROFILE,
        clone_dest=None,
        extra_env=env_map,
        native=native_nvram.launch_inputs("off"),
        admission_mode="shared",
        foreground_qualified=True,
        timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        if os.path.samefile(persistent_disk, CANONICAL_FIXTURE):
            raise FatalHarnessError("FATAL-HARNESS: persistent_disk aliases CANONICAL_FIXTURE")
        try:
            slot_run_dir = guest.lease_identity.run_dir
            exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
            if not mode_matrix.wait_for_desktop(guest.guard, 140.0):
                raise RuntimeError(f"Finder [READY] not reached in {leg_name}")

            time.sleep(2.0)
            inserted = volumes.optical_insert(
                guest.attach_rpc(), str(HOSTED_OPENGL_SETUP_ISO)
            )
            if not (inserted.get("ok") and inserted.get("present")):
                raise RuntimeError(f"optical_insert failed in {leg_name}: {inserted}")

            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=leg_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver,
                ("Hosted OpenGL Setup", "Hosted OpenGL"),
                focus_desktop=True,
                timeout=35.0,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            driver.key("esc")
            driver.type_text(app_name, delay=0.06)
            time.sleep(0.7)
            driver.key("super-o")

            modal_snap = driver.wait_for(
                lambda s: s.modal_active or s.front_window_is_dialog_record,
                timeout=30.0,
                step=f"{app_name} completion dialog",
            )
            (leg_dir / "completion.json").write_text(
                json.dumps(modal_snap.raw, indent=2) + "\n", encoding="utf-8"
            )
            console.capture(str(leg_dir / "completion.png"))
            dialog_detail = json.dumps(modal_snap.raw)
            if (
                "Hosted OpenGL setup stopped." in dialog_detail
                or expected_phrase not in dialog_detail
            ):
                raise RuntimeError(
                    f"{app_name} unexpected dialog (wanted {expected_phrase!r}): {dialog_detail}"
                )
            driver.key("return")
            final_snap = driver.wait_for(
                finder.is_finder_owner, timeout=25.0, step=f"{app_name} returned to Finder"
            )
            exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
            shutdown = guest.shutdown(timeout=90.0)
        finally:
            copy_slot_run_artifacts(slot_run_dir, leg_dir)
            terminate_bound_lease_if_unclean(
                exact_lease,
                start_floor=start_floor,
                cleanly_powered_down=bool(
                    shutdown
                    and shutdown.get("powerdown")
                    and shutdown.get("exit_code") == 0
                ),
                fallback_rundir=slot_run_dir,
            )

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"{leg_name} shutdown failed: {shutdown}")

    hfs_state = gl_matrix.inspect_hfs_opengl_state(persistent_disk)
    active_forks = tuple(hfs_state["libraries"].get("Extensions/OpenGLLibrary", ()))
    if action == "install":
        if active_forks != gl_matrix.HOSTED_OPENGL_FORKS:
            raise RuntimeError(
                f"expected active SheepRazor forks after install, got {hfs_state}"
            )
        backup_forks = tuple(
            hfs_state["libraries"].get("OpenGL Spike Backup/OpenGLLibrary", ())
        )
        if backup_forks != gl_matrix.APPLE_OPENGL_FORKS:
            raise RuntimeError(
                f"expected intact Apple backup forks after install, got {hfs_state}"
            )
    else:
        if active_forks != gl_matrix.APPLE_OPENGL_FORKS:
            raise RuntimeError(
                f"expected restored Apple OpenGLLibrary forks, got {hfs_state}"
            )

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel="on",
        snapshot=final_snap,
    )
    result = {
        "leg": leg_name,
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x persistent rollback clone",
        "action": action,
        "expected_phrase": expected_phrase,
        "hfs_state": hfs_state,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s5_hosted_opengl_probe_leg(
    *,
    persistent_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Run OpenGLTexturedProbe on SheepStation Display with BOTH 2D Accel and Hosted OpenGL on."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    exchange = gl_matrix.build_testout_disk(
        leg_dir, OPENGL_TEXTURED_PROBE_BIN, app_name="OpenGLTexturedProbe"
    )
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "on",
        "NS_OPENGL_SPIKE": "1",
        "NS_OPENGL_SPIKE_TIMINGS": "1",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None

    try:
        with GuestSession(
            persistent_disk,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=None,
            extra_env=env_map,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                if not mode_matrix.wait_for_desktop(guest.guard, 140.0):
                    raise RuntimeError("Finder [READY] not reached in s5b_hosted_opengl_probe")

                rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                if rpc_endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing")
                base.ensure_guest_mode(rpc_endpoint, 800, 600)

                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=leg_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    ("TestOut",),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text("OpenGLTexturedProbe", delay=0.06)
                time.sleep(0.7)
                gl_offset = len(guest.log_text())
                driver.key("super-o")
                gl_deadline = time.monotonic() + 30.0
                while (
                    time.monotonic() < gl_deadline
                    and "[OPENGL-SPIKE] selector=408 " not in guest.log_text()[gl_offset:]
                ):
                    time.sleep(0.4)
                final_snap = driver.wait_for(
                    finder.is_finder_owner,
                    timeout=40.0,
                    step="OpenGLTexturedProbe returned to Finder",
                )
                console.capture(str(leg_dir / "post-opengl-finder.png"))

                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown
                        and shutdown.get("powerdown")
                        and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

        journal = gl_matrix.read_testout_journal(
            exchange, leg_dir, journal_name="opengl_abi_probe.txt"
        )
    finally:
        exchange.unlink(missing_ok=True)

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"s5b_hosted_opengl_probe shutdown failed: {shutdown}")

    import run_host_opengl_pixel as gl_pixel

    gl_pixel.check_journal(journal, front_buffer=False)

    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    summaries = gl_matrix.HOST_SUMMARY.findall(boot_log)
    if [(s[0], s[1]) for s in summaries] != [("6", "0")]:
        raise RuntimeError(
            f"expected 6 swaps and 0 rejects in HOST_SUMMARY, got: {summaries}"
        )
    swaps = {"swaps": 6, "rejected": 0, "summaries": summaries}

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=True,
        expect_accel="on",
        snapshot=final_snap,
    )
    if common["qd2d"]["summary"]["completed"]["total"] <= 0:
        raise RuntimeError("expected active 2D acceleration alongside Hosted OpenGL")

    result = {
        "leg": "s5b_run_hosted_opengl_accel_on",
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x persistent rollback clone (2D Accel ON + Hosted OpenGL ON)",
        "opengl_swaps": swaps,
        "journal": journal,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s5_rollback_standard_leg(
    *,
    persistent_disk: Path,
    stock_probe_bin: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Cold-boot persistent_disk rolled back to Standard Display (NS_SHEEPSTATION_DISPLAY=0)."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    exchange = gl_matrix.build_testout_disk(
        leg_dir, stock_probe_bin, app_name="OpenGLStockProbe"
    )
    env_map = {
        **mode_matrix.STANDARD_DISPLAY_ENV,
        "NS_SHEEPSTATION_DISPLAY": "0",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None

    try:
        with GuestSession(
            persistent_disk,
            leg_dir / "ui",
            profile=PROFILE,
            clone_dest=None,
            extra_env=env_map,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            timeout=280,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
                if not mode_matrix.wait_for_desktop(guest.guard, 140.0):
                    raise RuntimeError("Finder [READY] not reached on Standard Display rollback")

                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=leg_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    ("TestOut",),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text("OpenGLStockProbe", delay=0.06)
                time.sleep(0.7)
                driver.key("super-o")
                time.sleep(3.0)
                final_snap = driver.wait_for(
                    finder.is_finder_owner,
                    timeout=35.0,
                    step="OpenGLStockProbe returned to Finder",
                )
                console.capture(str(leg_dir / "rollback-standard-finder.png"))

                exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                copy_slot_run_artifacts(slot_run_dir, leg_dir)
                terminate_bound_lease_if_unclean(
                    exact_lease,
                    start_floor=start_floor,
                    cleanly_powered_down=bool(
                        shutdown
                        and shutdown.get("powerdown")
                        and shutdown.get("exit_code") == 0
                    ),
                    fallback_rundir=slot_run_dir,
                )

        journal = gl_matrix.read_testout_journal(
            exchange, leg_dir, journal_name="opengl_stock.txt"
        )
    finally:
        exchange.unlink(missing_ok=True)

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"Standard Display rollback shutdown failed: {shutdown}")

    # Note: OpenGLStockProbe sets stock=pass only when display-model == 'SheepStation,Display';
    # on Standard Display rollback, display-model is 'NewSheep Virtual Display', entry-word is
    # 00000000 (SheepRazor bridge inactive), shared-library=1, and stock Apple software renderer
    # 00020200 (accelerated=0) is active.
    for tok in (
        "entry-word=00000000",
        "display-model=NewSheep Virtual Display",
        "shared-library=1",
        "renderer=00020200 accelerated=0",
    ):
        if tok not in journal:
            raise RuntimeError(f"OpenGLStockProbe missing {tok}:\n{journal}")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=False,
        expect_accel=None,
        snapshot=final_snap,
    )
    result = {
        "leg": "s5d_rollback_standard_display",
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x persistent rollback clone (Standard Display NS_SHEEPSTATION_DISPLAY=0)",
        "journal": journal,
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s5_rollback_ati_powerdown_leg(
    *,
    persistent_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Cold-boot persistent_disk rolled back to ATI Rage 128 Pro (NS_M18_DEV_ATI=1) + POWERDOWN."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    env_map = {
        "NS_M18_DEV_ATI": "1",
        "NS_OPENGL_SPIKE": "0",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_SDL_HIDE_WINDOW": "1",
    }

    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    shutdown: dict[str, Any] | None = None
    final_snap: Any = None

    with GuestSession(
        persistent_disk,
        leg_dir / "ui",
        profile=PROFILE,
        clone_dest=None,
        extra_env=env_map,
        native=native_nvram.launch_inputs("on"),
        admission_mode="shared",
        foreground_qualified=True,
        timeout=280,
        emulator_args=("--ether", "slirp", "--screen", "win/1024/768"),
    ) as guest:
        try:
            slot_run_dir = guest.lease_identity.run_dir
            exact_lease = verify_live_exact_lease(slot_run_dir, start_floor)
            if not mode_matrix.wait_for_desktop(guest.guard, 160.0):
                raise RuntimeError("Finder [READY] not reached on ATI Rage 128 Pro rollback")

            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=leg_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            final_snap = driver.wait_for(
                finder.is_finder_owner, timeout=25.0, step="ATI Rage 128 Pro Finder desktop"
            )
            console.capture(str(leg_dir / "rollback-ati-rage128-finder.png"))
            exact_lease_identity(slot_run_dir, min_start=start_floor, require_live=True)
            shutdown = guest.shutdown(timeout=90.0)
        finally:
            copy_slot_run_artifacts(slot_run_dir, leg_dir)
            terminate_bound_lease_if_unclean(
                exact_lease,
                start_floor=start_floor,
                cleanly_powered_down=bool(
                    shutdown
                    and shutdown.get("powerdown")
                    and shutdown.get("exit_code") == 0
                ),
                fallback_rundir=slot_run_dir,
            )

    if not shutdown or not shutdown.get("powerdown") or shutdown.get("exit_code") != 0:
        raise RuntimeError(f"ATI Rage 128 Pro rollback shutdown failed: {shutdown}")

    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    if "1002:5046" not in boot_log or "ATY,Rage128Ps" not in boot_log:
        raise RuntimeError("missing ATI Rage 128 Pro (1002:5046 / ATY,Rage128Ps) identity in boot.log")

    common = verify_common_boot_receipts(
        leg_dir,
        expected_build_id=expected_bin["binary_build_id"],
        expect_sheepstation=False,
        expect_accel=None,
        snapshot=final_snap,
    )
    result = {
        "leg": "s5e_rollback_ati_powerdown",
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x persistent rollback clone (ATI Rage 128 Pro NS_M18_DEV_ATI=1)",
        "exact_lease_identity": exact_lease,
        **expected_bin,
        "shutdown": shutdown,
        **common,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s5_ati_video_regression(
    *,
    system_disk: Path,
    leg_dir: Path,
    expected_bin: dict[str, str],
) -> dict[str, Any]:
    """Execute SheepShaver/e2e/run_ati_video.py regression against the rolled-back disk."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    cmd = [
        sys.executable,
        "-u",
        str(HERE / "run_ati_video.py"),
        "--system",
        str(system_disk),
        "--native-nvram",
        "on",
    ]
    proc = subprocess.run(
        cmd,
        cwd=HERE,
        capture_output=True,
        text=True,
        timeout=420,
        env={**os.environ, "NS_SDL_HIDE_WINDOW": "1"},
    )
    output = (proc.stdout or "") + "\n" + (proc.stderr or "")
    (leg_dir / "run_ati_video.stdout.log").write_text(output, encoding="utf-8")

    retained_m = re.search(r"^retained ATI artifacts: (\S+)$", output, re.M)
    retained_dir = Path(retained_m.group(1)) if retained_m else None
    lease_m = re.search(
        r"bound lease: pid=(\d+) start=(\d+) rundir=(\S+)", output
    )
    exact_lease: dict[str, Any] | None = None
    if retained_dir and retained_dir.is_dir():
        for name in ("boot.log", "launch", "prefs", "wrapper.log"):
            src = retained_dir / name
            if src.is_file():
                shutil.copy2(src, leg_dir / name)
        # Remove the temporary multi-GB APFS clone inside /tmp/ati-video-media-* after
        # retaining all logs so /tmp does not accumulate disk clones.
        for dsk in retained_dir.glob("*.dsk"):
            if not os.path.samefile(dsk, CANONICAL_FIXTURE):
                dsk.unlink(missing_ok=True)
    if (leg_dir / "launch").is_file():
        lkv = newworld.key_value_file(leg_dir / "launch")
        if lkv.get("binary_build_id") != expected_bin["binary_build_id"]:
            raise FatalHarnessError("FATAL-HARNESS: run_ati_video binary_build_id mismatch")
    if lease_m:
        exact_lease = {
            "emu_pid": int(lease_m.group(1)),
            "start_epoch": int(lease_m.group(2)),
            "rundir": lease_m.group(3),
            "start_token": f"{lease_m.group(2)}:{Path(lease_m.group(3)).name}",
        }

    if proc.returncode != 0 or "\nPASS\n" not in (proc.stdout or ""):
        raise RuntimeError(
            f"run_ati_video.py failed (rc={proc.returncode}):\n{output[-3000:]}"
        )

    boot_log = (leg_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    dserr = failure_bundle.analyze_dserr(boot_log)
    if dserr.status not in ("clean", "unmeasured"):
        raise RuntimeError(f"run_ati_video.py unexpected DSErr: {dserr.to_dict()}")
    fp_tool = mode_matrix.run_ss_fastpath_tool(leg_dir / "boot.log")

    pm4_m = re.search(r"^PM4 launches\s+:\s+(\d+)", output, re.M)
    gart_m = re.search(r"^GART fail\s+:\s+(\d+)\s+malformed:\s+(\d+)", output, re.M)
    result = {
        "leg": "s5e_run_ati_video_regression",
        "verdict": "PASS",
        "arm": "ROM v02.28 x VM on (guest-controlled, started) x rolled-back clone via newworld-ati-cursor-v0228",
        "exit_code": proc.returncode,
        "exact_lease_identity": exact_lease,
        "pm4_launches": int(pm4_m.group(1)) if pm4_m else None,
        "gart_fail": int(gart_m.group(1)) if gart_m else None,
        "malformed": int(gart_m.group(2)) if gart_m else None,
        "dserr": format_dserr(dserr),
        "ss_fastpath": fp_tool["stdout"],
        **expected_bin,
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _run_s5_launcher_geometry_and_r100_witnesses(leg_dir: Path) -> dict[str, Any]:
    """Run live silicon-sheep --acceptance CLI + Rust/Vitest/C++ adapter & r100 witnesses."""
    leg_dir.mkdir(parents=True, exist_ok=True)
    if not SILICON_SHEEP_BIN.is_file():
        raise FileNotFoundError(f"missing silicon-sheep release binary: {SILICON_SHEEP_BIN}")

    iso_path = Path(
        subprocess.check_output([str(SHEEP), "resolve", "iso-922"], cwd=REPO, text=True).strip()
    ).resolve()

    # 1. Live silicon-sheep --acceptance CLI per-adapter geometry & r100 retention witness.
    acceptance_trace: dict[str, Any] = {}
    with tempfile.TemporaryDirectory(prefix="w3-acceptance-lib-") as lib_tmp:
        lib_dir = Path(lib_tmp)
        req_path = lib_dir / "create-req.json"
        req_path.write_text(
            json.dumps(
                {
                    "name": "W3 Geometry & R100 Mac",
                    "romPath": "",
                    "ramMb": 256,
                    "osTarget": "macos922",
                    "machineTarget": "newworld",
                    "diskMode": "existing",
                    "diskSizeGb": 0,
                    "diskPath": str(iso_path),
                    "cdPath": "",
                    "screen": "win/1280/800",
                    "targetDiskMode": "none",
                    "systemDiskGib": 0,
                    "targetDiskPath": "",
                    "sheepssl": "off",
                },
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )

        def _acc(*cli_args: str) -> dict[str, Any]:
            proc = subprocess.run(
                [
                    str(SILICON_SHEEP_BIN),
                    "--acceptance",
                    cli_args[0],
                    "--library",
                    str(lib_dir),
                    *cli_args[1:],
                ],
                cwd=REPO,
                capture_output=True,
                text=True,
                check=True,
            )
            lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip().startswith("{")]
            if not lines:
                raise RuntimeError(f"no JSON event emitted by --acceptance {cli_args}: {proc.stdout}")
            return json.loads(lines[-1])

        created = _acc("create", "--request", str(req_path))
        vm_id = created["profile"]["id"]
        vm_dir = lib_dir / vm_id

        # Switch to Default at win/1280/800, then to SheepStation Display and update geometry to win/1024/768.
        set_def = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "default", "--remember", "true")
        set_ss = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "sheepstation", "--remember", "true")
        if set_ss["profile"].get("graphics_adapter") != "sheepstation":
            raise RuntimeError(f"expected graphics_adapter='sheepstation', got {set_ss}")

        # Simulate confirmed resize on SheepStation Display to win/1024/768 in prefs & vms.json.
        vms_json_path = lib_dir / "vms.json"
        records = json.loads(vms_json_path.read_text(encoding="utf-8"))
        if isinstance(records, dict) and "profiles" in records:
            records["profiles"][0]["screen"] = "win/1024/768"
        else:
            records[0]["screen"] = "win/1024/768"
        vms_json_path.write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        prefs_path = vm_dir / "prefs"
        prefs_txt = prefs_path.read_text(encoding="utf-8")
        prefs_txt = re.sub(r"(?m)^screen\s+\S+$", "screen win/1024/768", prefs_txt)
        prefs_path.write_text(prefs_txt, encoding="utf-8")

        # Roll back SheepStation -> Rage 128 -> Default -> SheepStation!
        to_rage = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "rage128")
        back_def = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "default")
        if back_def["profile"]["screen"] != "win/1280/800":
            raise RuntimeError(
                f"Default remembered geometry win/1280/800 not restored: {back_def['profile']}"
            )
        back_ss = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "sheepstation")
        if back_ss["profile"]["screen"] != "win/1024/768":
            raise RuntimeError(
                f"SheepStation remembered geometry win/1024/768 not restored: {back_ss['profile']}"
            )

        # Verify Radeon R100 ('r100') profile retention through --acceptance set-graphics-adapter & profile!
        to_r100 = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "r100")
        prof_r100 = _acc("profile", "--id", vm_id)["profile"]
        if (
            not prof_r100.get("r100_graphics")
            or prof_r100.get("ati_graphics")
            or to_r100.get("adapter") != "r100"
        ):
            raise RuntimeError(f"R100 profile retention failed: {to_r100} / {prof_r100}")

        # Return R100 -> Default -> restores Default's remembered win/1280/800!
        after_r100_def = _acc("set-graphics-adapter", "--id", vm_id, "--adapter", "default")
        if after_r100_def["profile"]["screen"] != "win/1280/800":
            raise RuntimeError(
                f"Default geometry not restored after R100 round-trip: {after_r100_def}"
            )

        acceptance_trace = {
            "vm_id": vm_id,
            "default_initial_screen": set_def["profile"]["screen"],
            "sheepstation_set_adapter": set_ss["profile"]["graphics_adapter"],
            "rage128_ati_graphics": to_rage["profile"]["ati_graphics"],
            "restored_default_screen": back_def["profile"]["screen"],
            "restored_sheepstation_screen": back_ss["profile"]["screen"],
            "graphics_adapter_screens": back_ss["profile"].get("graphics_adapter_screens"),
            "r100_retained_adapter": to_r100["adapter"],
            "r100_flag": prof_r100["r100_graphics"],
            "post_r100_default_screen": after_r100_def["profile"]["screen"],
        }

    # 2. Targeted Rust unit/integration tests in SheepStation/src-tauri.
    rust_filters = (
        "sheepstation_adapter_persistence_downgrade_and_policy_v0_migration",
        "per_adapter_geometry_retention_validation_and_safe_mode_fallback",
        "duplicate_profile_preserves_sheepstation_adapter_remember_and_geometries",
        "snapshot_graphics_adapter_and_capability_compat_with_legacy_v1_fixture",
        "test_graphics_adapter_atomic_save_remember_legacy_toggle_repair_and_suspended_block",
        "test_prelaunch_snapshot_compat_refuses_without_deleting_snapshot_or_creating_overlays",
        "rage128_can_follow_but_r100_stays_fixed",
        "restore_config_fields_restores_sheepstation_adapter_remember_and_geometries",
        "build_guest_status_inputs_enables_dynamic_resize_for_sheepstation_and_blocks_r100_or_conflict",
        "sheepvm_import_never_infers_sheepstation_and_falls_back_on_oversized_geometry",
    )
    rust_results: dict[str, Any] = {}
    for filt in rust_filters:
        proc = subprocess.run(
            ["cargo", "test", "--locked", filt, "--", "--exact", "--nocapture"],
            cwd=REPO / "SheepStation" / "src-tauri",
            capture_output=True,
            text=True,
            timeout=180,
        )
        # Fallback without --exact because module path prefixes test names in cargo test.
        if proc.returncode != 0 or "1 passed;" not in proc.stdout:
            proc = subprocess.run(
                ["cargo", "test", "--locked", filt, "--", "--test-threads=1"],
                cwd=REPO / "SheepStation" / "src-tauri",
                capture_output=True,
                text=True,
                timeout=180,
            )
        if proc.returncode != 0 or "0 failed" not in proc.stdout or "passed;" not in proc.stdout:
            raise RuntimeError(
                f"Rust test {filt} failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
            )
        m_pass = re.search(r"test result: ok\. (\d+) passed;", proc.stdout)
        if not m_pass or int(m_pass.group(1)) < 1:
            raise RuntimeError(f"Rust test {filt} matched 0 tests:\n{proc.stdout}")
        rust_results[filt] = {"passed": int(m_pass.group(1))}

    # 3. Targeted Vitest frontend tests (adapter picker, R100 retention, geometry/pref policy).
    vitest_proc = subprocess.run(
        [
            "pnpm",
            "vitest",
            "run",
            "src/shared/graphics-start-choice.test.ts",
            "src/settings/pref-policy.test.ts",
            "src/settings/hardware-pages.test.ts",
            "src/settings/sections.test.ts",
        ],
        cwd=REPO / "SheepStation",
        capture_output=True,
        text=True,
        timeout=120,
    )
    (leg_dir / "vitest.log").write_text(
        (vitest_proc.stdout or "") + "\n" + (vitest_proc.stderr or ""),
        encoding="utf-8",
    )
    if vitest_proc.returncode != 0:
        raise RuntimeError(f"Vitest adapter/r100 suite failed:\n{vitest_proc.stdout}\n{vitest_proc.stderr}")

    # 4. C++ machine_profile & vm_snapshot unit suites + video mode generation sync test.
    for target_bin in (
        "test_machine_profile",
        "test_vm_snapshot",
        "test_nqd_geometry",
        "test_display_modes",
    ):
        subprocess.run(
            ["make", "-C", str(SHEEPSHAVER / "src" / "machine"), target_bin],
            cwd=REPO,
            capture_output=True,
            text=True,
            check=True,
        )
        subprocess.run(
            [str(SHEEPSHAVER / "src" / "machine" / target_bin)],
            cwd=REPO,
            capture_output=True,
            text=True,
            check=True,
        )

    mode_pol_proc = subprocess.run(
        [sys.executable, str(TOOLS / "test_video_mode_policy.py")],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    )

    result = {
        "leg": "s5f_launcher_geometry_and_r100_witnesses",
        "verdict": "PASS",
        "acceptance_cli_roundtrip": acceptance_trace,
        "rust_tests": rust_results,
        "vitest_exit_code": vitest_proc.returncode,
        "video_mode_policy_tests": "OK",
        "mode_policy_stderr": mode_pol_proc.stderr.strip(),
    }
    (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


# ============================================================================
# Single-Leg Subprocess Dispatcher (isolates VNC Twisted reactor & native NVRAM)
# ============================================================================

def _dispatch_single_subleg(args: argparse.Namespace) -> int:
    expected_bin = compute_binary_identity()
    sub = args.single_subleg
    leg_dir = args.leg_dir.resolve()

    if sub in ("s1_install_on", "s1_install_off"):
        accel = "on" if sub.endswith("_on") else "off"
        _run_s1_optical_install_leg(
            accel_mode=accel,
            target_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub in ("s1_target_on", "s1_target_off"):
        accel = "on" if sub.endswith("_on") else "off"
        _run_s1_installed_target_leg(
            accel_mode=accel,
            target_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "prepare_vm_off_seed":
        qd_suite.prepare_symmetric_vm_off_seed(
            CANONICAL_FIXTURE, args.target_disk.resolve(), leg_dir
        )
        return 0

    if sub == "s2_reopen_once_vmon":
        _run_s2_mode_reopen_accel_leg(
            leg_name=sub,
            boot_source=CANONICAL_FIXTURE,
            guest_vm_mode="on",
            reopen_fail_spec="1280x800:once",
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s2_reopen_once_vmoff":
        _run_s2_mode_reopen_accel_leg(
            leg_name=sub,
            boot_source=args.vm_off_seed.resolve(),
            guest_vm_mode="off-guest",
            reopen_fail_spec="1280x800:once",
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s2_reopen_double_fallback_vmon":
        _run_s2_mode_reopen_accel_leg(
            leg_name=sub,
            boot_source=CANONICAL_FIXTURE,
            guest_vm_mode="on",
            reopen_fail_spec="1440x900:twice",
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s3_restart_vmon":
        _run_s3_restart_accel_leg(
            leg_name=sub,
            boot_source=CANONICAL_FIXTURE,
            guest_vm_mode="on",
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s3_restart_vmoff":
        _run_s3_restart_accel_leg(
            leg_name=sub,
            boot_source=args.vm_off_seed.resolve(),
            guest_vm_mode="off-guest",
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s4_capture_sheepstation":
        _run_s4_capture_snapshot_leg(
            adapter="sheepstation",
            capture_accel="on",
            bundle_dir=args.bundle_dir.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s4_capture_sheepstation_accel_off":
        _run_s4_capture_snapshot_leg(
            adapter="sheepstation",
            capture_accel="off",
            bundle_dir=args.bundle_dir.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s4_capture_default":
        _run_s4_capture_snapshot_leg(
            adapter="default",
            bundle_dir=args.bundle_dir.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s4_refuse_save_hosted_opengl":
        _run_s4_refuse_save_hosted_opengl_leg(
            leg_dir=leg_dir, expected_bin=expected_bin
        )
        return 0

    if sub in ("s4_resume_sheepstation_accel_on", "s4_resume_sheepstation_accel_off"):
        resume_accel = "on" if sub.endswith("_on") else "off"
        bdir = args.bundle_dir.resolve()
        before = bundle_tree_digests(bdir)
        _run_s4_resume_sheepstation_leg(
            resume_accel=resume_accel,
            captured_with_accel=True,
            bundle_dir=bdir,
            digests_before=before,
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s4_resume_sheepstation_default_accel_off":
        bdir = args.bundle_dir.resolve()
        before = bundle_tree_digests(bdir)
        _run_s4_resume_sheepstation_leg(
            resume_accel="off",
            captured_with_accel=False,
            bundle_dir=bdir,
            digests_before=before,
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s5a_install_hosted_opengl":
        _run_s5_disc_exchange_leg(
            leg_name=sub,
            action="install",
            persistent_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s5b_run_hosted_opengl_accel_on":
        _run_s5_hosted_opengl_probe_leg(
            persistent_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s5c_restore_apple_opengl":
        _run_s5_disc_exchange_leg(
            leg_name=sub,
            action="restore",
            persistent_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s5d_rollback_standard_display":
        _run_s5_rollback_standard_leg(
            persistent_disk=args.target_disk.resolve(),
            stock_probe_bin=args.stock_probe_bin.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    if sub == "s5e_rollback_ati_powerdown":
        _run_s5_rollback_ati_powerdown_leg(
            persistent_disk=args.target_disk.resolve(),
            leg_dir=leg_dir,
            expected_bin=expected_bin,
        )
        return 0

    raise ValueError(f"unknown --single-subleg {sub!r}")


def _invoke_subleg(
    subleg: str,
    leg_dir: Path,
    *,
    use_native_nvram: bool,
    shared_nvram_root: Path | None = None,
    reuse_shared_nvram: bool = False,
    extra_args: tuple[str, ...] = (),
    skip_passed: bool = False,
    max_aaud_attempts: int = 5,
) -> dict[str, Any]:
    res_path = leg_dir / "result.json"
    if skip_passed and res_path.is_file():
        existing = json.loads(res_path.read_text(encoding="utf-8"))
        if existing.get("verdict") == "PASS":
            print(f"=== Reusing PASS receipt for {subleg} ({res_path}) ===", flush=True)
            return existing

    for attempt in range(1, max_aaud_attempts + 1):
        shutil.rmtree(leg_dir, ignore_errors=True)
        leg_dir.mkdir(parents=True, exist_ok=True)
        print(
            f"\n=== Running Wave 3 sub-leg: {subleg} (attempt {attempt}) -> {leg_dir} ===",
            flush=True,
        )

        inner_argv = [
            sys.executable,
            "-u",
            str(Path(__file__).resolve()),
            "--single-subleg",
            subleg,
            "--leg-dir",
            str(leg_dir),
            *extra_args,
        ]
        if not use_native_nvram:
            cmd = inner_argv
        elif reuse_shared_nvram:
            if shared_nvram_root is None:
                raise ValueError("reuse_shared_nvram requires shared_nvram_root")
            creator = native_nvram.creator_path()
            bundle = (shared_nvram_root / "vm.sheepvm").resolve()
            id_file = bundle / "nvram-state" / "identity.json"
            device_id = json.loads(id_file.read_text(encoding="utf-8"))["id"]
            cmd = [
                str(creator),
                "--nvram-exec",
                "--bundle",
                str(bundle),
                "--device",
                str(device_id),
                "--",
                *inner_argv,
            ]
        else:
            nv_root = (
                shared_nvram_root.resolve()
                if shared_nvram_root is not None
                else (leg_dir / "nvram_bundle").resolve()
            )
            shutil.rmtree(nv_root, ignore_errors=True)
            nv_root.mkdir(parents=True, exist_ok=True)
            bundle = nv_root / "vm.sheepvm"
            bundle.mkdir(mode=0o700)
            bundle = bundle.resolve()
            creator = native_nvram.creator_path()
            cmd = [
                str(creator),
                "--nvram-exec",
                "--bundle",
                str(bundle),
                "--create",
                "--",
                *inner_argv,
            ]

        proc = subprocess.run(cmd, cwd=REPO)
        if proc.returncode == 0:
            if subleg == "prepare_vm_off_seed":
                return {"leg": subleg, "verdict": "PASS"}
            return json.loads(res_path.read_text(encoding="utf-8"))

        # Retain pre-Finder VM-off AWACS 'aaud' (61617564) spin and retry cleanly;
        # any other failure fails closed immediately without retry.
        boot_log_file = leg_dir / "boot.log"
        boot_txt = (
            boot_log_file.read_text(encoding="utf-8", errors="replace")
            if boot_log_file.is_file()
            else ""
        )
        if qd_suite.AAUD_SPIN_RE.search(boot_txt) and attempt < max_aaud_attempts:
            retain_dir = leg_dir.parent / f"retained_{subleg}_aaud_spin_run{attempt}"
            shutil.rmtree(retain_dir, ignore_errors=True)
            shutil.copytree(leg_dir, retain_dir)
            print(
                f"  [WARN] {subleg} hit pre-Finder VM-off AWACS 'aaud' spin "
                f"(attempt {attempt}/{max_aaud_attempts}); retained at {retain_dir}",
                flush=True,
            )
            continue

        raise RuntimeError(f"sub-leg {subleg} failed with exit code {proc.returncode}")

    raise RuntimeError(f"sub-leg {subleg} exhausted {max_aaud_attempts} 'aaud' attempts")


def verify_clean_host_slots() -> dict[str, Any]:
    """Run ss-reap.sh --list and verify zero active or orphaned w3-qualification wrappers."""
    proc = subprocess.run(
        [str(SS_REAP), "--list"],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    )
    out = proc.stdout
    orphans: list[str] = []
    # Split before the static help footers at '=== live ...' and inspect each slotN block.
    slot_section = out.split("=== live ", 1)[0]
    blocks = re.split(r"(?m)^(?=slot\d+\s+)", slot_section)
    for blk in blocks:
        m = re.match(r"^(slot\d+)\s+(\S+)", blk)
        if not m:
            continue
        slot_name, status = m.group(1), m.group(2)
        owns_our_worktree = str(REPO) in blk or "w3-qualification" in blk
        if owns_our_worktree and status not in ("FINISHED", "FREE"):
            orphans.append(f"{slot_name}:{status}:{blk.splitlines()[0]}")
        elif "ORPHAN" in status and owns_our_worktree:
            orphans.append(f"{slot_name}:{status}:{blk.splitlines()[0]}")
    # Also check the unleased / ss-visual-capture sections for our worktree path.
    for tail_sec in out.split("=== live ")[1:]:
        body_lines = [
            ln
            for ln in tail_sec.splitlines()[1:]
            if ln.strip()
            and not ln.strip().startswith("(none)")
            and not ln.strip().startswith("NOTE:")
            and not ln.strip().startswith("A wrapper ")
            and not ln.strip().startswith("ORPHAN-WRAPPER ")
            and not ln.strip().startswith("known cause;")
        ]
        for ln in body_lines:
            if str(REPO) in ln or "w3-qualification" in ln:
                orphans.append(f"unleased:{ln.strip()}")
    if orphans:
        raise RuntimeError(
            f"ss-reap.sh --list detected live or orphaned w3-qualification slots: {orphans}\n{out}"
        )
    return {
        "verdict": "PASS",
        "orphans": [],
        "raw_output": out,
    }


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--artifacts-dir", type=Path, default=DEFAULT_ARTIFACTS)
    ap.add_argument(
        "--scenarios",
        default="all",
        help=f"Comma-separated subset of {ALL_SCENARIOS} or 'all'",
    )
    ap.add_argument(
        "--skip-passed",
        action="store_true",
        help="Reuse existing PASS result.json sub-leg receipts in --artifacts-dir",
    )
    # Internal single-subleg child arguments:
    ap.add_argument("--single-subleg", default=None)
    ap.add_argument("--leg-dir", type=Path, default=None)
    ap.add_argument("--target-disk", type=Path, default=None)
    ap.add_argument("--vm-off-seed", type=Path, default=None)
    ap.add_argument("--bundle-dir", type=Path, default=None)
    ap.add_argument("--stock-probe-bin", type=Path, default=None)
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    if args.single_subleg is not None:
        return _dispatch_single_subleg(args)

    artifacts_root = args.artifacts_dir.resolve()
    artifacts_root.mkdir(parents=True, exist_ok=True)

    if args.scenarios.strip().lower() == "all":
        selected = list(ALL_SCENARIOS)
    else:
        selected = [s.strip() for s in args.scenarios.split(",") if s.strip()]
        bad = [s for s in selected if s not in ALL_SCENARIOS]
        if bad:
            raise ValueError(f"unknown scenarios {bad}; valid={ALL_SCENARIOS}")

    expected_bin = compute_binary_identity()
    print(
        f"=== Wave 3 Integrated SheepStation Display Qualification ===\n"
        f"  binary_build_id : {expected_bin['binary_build_id']}\n"
        f"  binary_sha256   : {expected_bin['binary_sha256']}\n"
        f"  artifacts_root  : {artifacts_root}\n"
        f"  scenarios       : {selected}",
        flush=True,
    )

    fixtures_before = verify_canonical_fixtures(compute_sha256=True)
    (artifacts_root / "fixtures-before.json").write_text(
        json.dumps(fixtures_before, indent=2) + "\n", encoding="utf-8"
    )
    probes_manifest = ensure_probes_and_discs(artifacts_root)
    (artifacts_root / "probes-manifest.json").write_text(
        json.dumps(probes_manifest, indent=2) + "\n", encoding="utf-8"
    )

    scenario_receipts: dict[str, Any] = {}

    # ------------------------------------------------------------------
    # Scenario 1: Clean iso-922 Install/Boot -> Finder (ACCEL=on & off)
    # ------------------------------------------------------------------
    if "s1_iso922_install" in selected:
        s1_dir = artifacts_root / "s1_iso922_install"
        s1_dir.mkdir(parents=True, exist_ok=True)
        s1_results: dict[str, Any] = {}
        for accel in ("on", "off"):
            arm_dir = s1_dir / f"accel_{accel}"
            arm_dir.mkdir(parents=True, exist_ok=True)
            inst_res_file = arm_dir / "install_boot" / "result.json"
            targ_res_file = arm_dir / "installed_target_boot" / "result.json"
            if (
                args.skip_passed
                and inst_res_file.is_file()
                and targ_res_file.is_file()
            ):
                r_inst = json.loads(inst_res_file.read_text(encoding="utf-8"))
                r_targ = json.loads(targ_res_file.read_text(encoding="utf-8"))
                if r_inst.get("verdict") == "PASS" and r_targ.get("verdict") == "PASS":
                    print(
                        f"=== Reusing PASS receipts for Scenario 1 accel={accel} ===",
                        flush=True,
                    )
                    s1_results[f"accel_{accel}"] = {
                        "install_boot": r_inst,
                        "installed_target_boot": r_targ,
                    }
                    continue

            shared_nv = arm_dir / "shared_nvram"
            target_dsk = arm_dir / f"clean-922-accel-{accel}.dsk"
            target_dsk.unlink(missing_ok=True)
            try:
                r_inst: dict[str, Any] | None = None
                last_err: Exception | None = None
                for attempt in (1, 2):
                    target_dsk.unlink(missing_ok=True)
                    inst_dir = arm_dir / "install_boot"
                    shutil.rmtree(inst_dir, ignore_errors=True)
                    try:
                        r_inst = _invoke_subleg(
                            f"s1_install_{accel}",
                            inst_dir,
                            use_native_nvram=True,
                            shared_nvram_root=shared_nv,
                            reuse_shared_nvram=False,
                            extra_args=("--target-disk", str(target_dsk)),
                            skip_passed=False,
                        )
                        break
                    except Exception as exc:
                        last_err = exc
                        retain_tag = f"retained_failed_install_run{attempt}"
                        retain_dst = arm_dir / retain_tag
                        shutil.rmtree(retain_dst, ignore_errors=True)
                        if inst_dir.is_dir():
                            shutil.copytree(inst_dir, retain_dst)
                        print(
                            f"  [WARN] s1_install_{accel} attempt {attempt} failed ({exc}); "
                            f"retained in {retain_dst}",
                            flush=True,
                        )
                if r_inst is None:
                    assert last_err is not None
                    raise last_err

                r_targ = _invoke_subleg(
                    f"s1_target_{accel}",
                    arm_dir / "installed_target_boot",
                    use_native_nvram=True,
                    shared_nvram_root=shared_nv,
                    reuse_shared_nvram=True,
                    extra_args=("--target-disk", str(target_dsk)),
                    skip_passed=False,
                )
                s1_results[f"accel_{accel}"] = {
                    "install_boot": r_inst,
                    "installed_target_boot": r_targ,
                }
            finally:
                target_dsk.unlink(missing_ok=True)
        scenario_receipts["s1_iso922_install"] = s1_results

    # Prepare shared private VM-off seed once if Scenario 2 or 3 is selected.
    vm_off_seed_path = artifacts_root / "prep_vm_off_seed" / "vm-off-seed.dsk"
    need_vm_off_seed = any(
        s in selected for s in ("s2_mode_reopen_accel", "s3_finder_restart_accel")
    )
    try:
        if need_vm_off_seed and not vm_off_seed_path.is_file():
            seed_dir = artifacts_root / "prep_vm_off_seed"
            seed_dir.mkdir(parents=True, exist_ok=True)
            _invoke_subleg(
                "prepare_vm_off_seed",
                seed_dir / "prepare_boot",
                use_native_nvram=False,
                extra_args=("--target-disk", str(vm_off_seed_path)),
                skip_passed=False,
            )

        # ------------------------------------------------------------------
        # Scenario 2: Live Mode/Depth Switch + Reopen Failure Recovery + 2D
        # ------------------------------------------------------------------
        if "s2_mode_reopen_accel" in selected:
            s2_dir = artifacts_root / "s2_mode_reopen_accel"
            s2_dir.mkdir(parents=True, exist_ok=True)
            s2_vmon = _invoke_subleg(
                "s2_reopen_once_vmon",
                s2_dir / "reopen_once_vmon",
                use_native_nvram=True,
                skip_passed=args.skip_passed,
            )
            s2_vmoff = _invoke_subleg(
                "s2_reopen_once_vmoff",
                s2_dir / "reopen_once_vmoff",
                use_native_nvram=False,
                extra_args=("--vm-off-seed", str(vm_off_seed_path)),
                skip_passed=args.skip_passed,
            )
            s2_double = _invoke_subleg(
                "s2_reopen_double_fallback_vmon",
                s2_dir / "reopen_double_fallback_vmon",
                use_native_nvram=True,
                skip_passed=args.skip_passed,
            )
            scenario_receipts["s2_mode_reopen_accel"] = {
                "reopen_once_vmon": s2_vmon,
                "reopen_once_vmoff": s2_vmoff,
                "reopen_double_fallback_vmon": s2_double,
            }

        # ------------------------------------------------------------------
        # Scenario 3: Authentic Finder Special -> Restart (same emu_pid)
        # ------------------------------------------------------------------
        if "s3_finder_restart_accel" in selected:
            s3_dir = artifacts_root / "s3_finder_restart_accel"
            s3_dir.mkdir(parents=True, exist_ok=True)
            s3_vmon = _invoke_subleg(
                "s3_restart_vmon",
                s3_dir / "restart_vmon",
                use_native_nvram=True,
                skip_passed=args.skip_passed,
            )
            s3_vmoff = _invoke_subleg(
                "s3_restart_vmoff",
                s3_dir / "restart_vmoff",
                use_native_nvram=False,
                extra_args=("--vm-off-seed", str(vm_off_seed_path)),
                skip_passed=args.skip_passed,
            )
            scenario_receipts["s3_finder_restart_accel"] = {
                "restart_vmon": s3_vmon,
                "restart_vmoff": s3_vmoff,
            }
    finally:
        if vm_off_seed_path.exists():
            try:
                os.chflags(vm_off_seed_path, 0)
            except OSError:
                pass
            vm_off_seed_path.unlink(missing_ok=True)

    # ------------------------------------------------------------------
    # Scenario 4: Saved-Session Create/Resume + Non-Destructive Refusals
    # ------------------------------------------------------------------
    if "s4_snapshot_lifecycle" in selected:
        s4_dir = artifacts_root / "s4_snapshot_lifecycle"
        s4_dir.mkdir(parents=True, exist_ok=True)
        ss_bundle = s4_dir / "bundle-sheepstation"
        def_bundle = s4_dir / "bundle-default"

        s4_leg_map = (
            ("capture_sheepstation_accel_on", "01_capture_sheepstation"),
            ("capture_default", "02_capture_default"),
            ("refuse_save_hosted_opengl", "03_refuse_save_hosted_opengl"),
            ("refuse_resume_hosted_opengl", "04_refuse_resume_hosted_opengl"),
            ("refuse_cross_sheepstation_to_default", "05_refuse_cross_sheepstation_to_default"),
            ("refuse_cross_sheepstation_to_rage128", "06_refuse_cross_sheepstation_to_rage128"),
            ("refuse_cross_default_to_sheepstation", "07_refuse_cross_default_to_sheepstation"),
            ("resume_sheepstation_accel_on", "08_resume_sheepstation_accel_on"),
            ("resume_sheepstation_accel_off", "09_resume_sheepstation_accel_off"),
            ("capture_sheepstation_accel_off", "10_capture_sheepstation_accel_off"),
            ("resume_sheepstation_default_accel_off", "11_resume_sheepstation_default_accel_off"),
        )
        s4_cached: dict[str, Any] = {}
        if args.skip_passed and ss_bundle.is_dir():
            all_ok = True
            for key, sub_d in s4_leg_map:
                rf = s4_dir / sub_d / "result.json"
                if not rf.is_file():
                    all_ok = False
                    break
                rd = json.loads(rf.read_text(encoding="utf-8"))
                if (
                    rd.get("verdict") != "PASS"
                    or rd.get("binary_build_id") != expected_bin["binary_build_id"]
                ):
                    all_ok = False
                    break
                s4_cached[key] = rd
            if all_ok:
                print("=== Reusing all 11 PASS receipts for Scenario 4 ===", flush=True)
                s4_cached["retained_sheepstation_bundle"] = str(ss_bundle)
                scenario_receipts["s4_snapshot_lifecycle"] = s4_cached

        if "s4_snapshot_lifecycle" not in scenario_receipts:
            cap_ss = _invoke_subleg(
                "s4_capture_sheepstation",
                s4_dir / "01_capture_sheepstation",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(ss_bundle)),
                skip_passed=args.skip_passed and ss_bundle.is_dir(),
            )
            cap_def = _invoke_subleg(
                "s4_capture_default",
                s4_dir / "02_capture_default",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(def_bundle)),
                skip_passed=args.skip_passed and def_bundle.is_dir(),
            )
            ref_save_gl = _invoke_subleg(
                "s4_refuse_save_hosted_opengl",
                s4_dir / "03_refuse_save_hosted_opengl",
                use_native_nvram=False,
                skip_passed=args.skip_passed,
            )

            ss_digests = bundle_tree_digests(ss_bundle)
            def_digests = bundle_tree_digests(def_bundle)

            ref_resume_gl = _run_s4_restore_refusal_case(
                case_name="s4_refuse_resume_hosted_opengl",
                bundle_dir=ss_bundle,
                digests_before=ss_digests,
                runtime_adapter="sheepstation",
                hosted_opengl=True,
                expected_reason_substr="Hosted OpenGL is enabled",
                leg_dir=s4_dir / "04_refuse_resume_hosted_opengl",
                expected_bin=expected_bin,
            )
            ref_ss_to_def = _run_s4_restore_refusal_case(
                case_name="s4_refuse_cross_sheepstation_to_default",
                bundle_dir=ss_bundle,
                digests_before=ss_digests,
                runtime_adapter="default",
                hosted_opengl=False,
                expected_reason_substr="graphics_adapter mismatch",
                leg_dir=s4_dir / "05_refuse_cross_sheepstation_to_default",
                expected_bin=expected_bin,
            )
            ref_ss_to_rage = _run_s4_restore_refusal_case(
                case_name="s4_refuse_cross_sheepstation_to_rage128",
                bundle_dir=ss_bundle,
                digests_before=ss_digests,
                runtime_adapter="rage128",
                hosted_opengl=False,
                expected_reason_substr="mismatch",
                leg_dir=s4_dir / "06_refuse_cross_sheepstation_to_rage128",
                expected_bin=expected_bin,
            )
            ref_def_to_ss = _run_s4_restore_refusal_case(
                case_name="s4_refuse_cross_default_to_sheepstation",
                bundle_dir=def_bundle,
                digests_before=def_digests,
                runtime_adapter="sheepstation",
                hosted_opengl=False,
                expected_reason_substr="graphics_adapter mismatch",
                leg_dir=s4_dir / "07_refuse_cross_default_to_sheepstation",
                expected_bin=expected_bin,
            )

            res_ss_on = _invoke_subleg(
                "s4_resume_sheepstation_accel_on",
                s4_dir / "08_resume_sheepstation_accel_on",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(ss_bundle)),
                skip_passed=args.skip_passed,
            )
            if bundle_tree_digests(ss_bundle) != ss_digests:
                raise RuntimeError("bundle-sheepstation changed after ACCEL=on resume")

            res_ss_off = _invoke_subleg(
                "s4_resume_sheepstation_accel_off",
                s4_dir / "09_resume_sheepstation_accel_off",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(ss_bundle)),
                skip_passed=args.skip_passed,
            )
            if bundle_tree_digests(ss_bundle) != ss_digests:
                raise RuntimeError("bundle-sheepstation changed after ACCEL=off resume")
            shutil.rmtree(def_bundle, ignore_errors=True)

            ss_off_bundle = s4_dir / "bundle-sheepstation-accel-off"
            cap_ss_off = _invoke_subleg(
                "s4_capture_sheepstation_accel_off",
                s4_dir / "10_capture_sheepstation_accel_off",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(ss_off_bundle)),
                skip_passed=args.skip_passed and ss_off_bundle.is_dir(),
            )
            ss_off_digests = bundle_tree_digests(ss_off_bundle)
            res_ss_default_off = _invoke_subleg(
                "s4_resume_sheepstation_default_accel_off",
                s4_dir / "11_resume_sheepstation_default_accel_off",
                use_native_nvram=False,
                extra_args=("--bundle-dir", str(ss_off_bundle)),
                skip_passed=args.skip_passed,
            )
            if bundle_tree_digests(ss_off_bundle) != ss_off_digests:
                raise RuntimeError("bundle-sheepstation-accel-off changed after resume")
            shutil.rmtree(ss_off_bundle, ignore_errors=True)

            scenario_receipts["s4_snapshot_lifecycle"] = {
                "capture_sheepstation_accel_on": cap_ss,
                "capture_default": cap_def,
                "refuse_save_hosted_opengl": ref_save_gl,
                "refuse_resume_hosted_opengl": ref_resume_gl,
                "refuse_cross_sheepstation_to_default": ref_ss_to_def,
                "refuse_cross_sheepstation_to_rage128": ref_ss_to_rage,
                "refuse_cross_default_to_sheepstation": ref_def_to_ss,
                "resume_sheepstation_accel_on": res_ss_on,
                "resume_sheepstation_accel_off": res_ss_off,
                "capture_sheepstation_accel_off": cap_ss_off,
                "resume_sheepstation_default_accel_off": res_ss_default_off,
                "retained_sheepstation_bundle": str(ss_bundle),
            }

    # ------------------------------------------------------------------
    # Scenario 5: Hosted OpenGL -> Restore Apple OpenGL -> Rollback
    # ------------------------------------------------------------------
    if "s5_opengl_restore_rollback" in selected:
        s5_dir = artifacts_root / "s5_opengl_restore_rollback"
        s5_dir.mkdir(parents=True, exist_ok=True)
        s5_boot_map = (
            ("install_hosted_opengl", "01_install_hosted_opengl"),
            ("run_hosted_opengl_accel_on", "02_run_hosted_opengl_accel_on"),
            ("restore_apple_opengl", "03_restore_apple_opengl"),
            ("rollback_standard_display", "04_rollback_standard_display"),
            ("rollback_ati_video_gate", "05_rollback_ati_video_gate"),
            ("rollback_ati_powerdown", "06_rollback_ati_powerdown"),
        )
        s5_boot_cached: dict[str, Any] = {}
        boots_all_ok = False
        if args.skip_passed:
            boots_all_ok = True
            for key, sub_d in s5_boot_map:
                rf = s5_dir / sub_d / "result.json"
                if not rf.is_file():
                    boots_all_ok = False
                    break
                rd = json.loads(rf.read_text(encoding="utf-8"))
                if (
                    rd.get("verdict") != "PASS"
                    or rd.get("binary_build_id") != expected_bin["binary_build_id"]
                ):
                    boots_all_ok = False
                    break
                s5_boot_cached[key] = rd
            if boots_all_ok:
                print("=== Reusing all 6 PASS boot receipts for Scenario 5 ===", flush=True)

        if not boots_all_ok:
            stock_probe = Path(probes_manifest["OpenGLStockProbe.bin"]["path"])
            rollback_clone = s5_dir / "rollback-journey.dsk"
            rollback_clone.unlink(missing_ok=True)
            clone_disk(CANONICAL_FIXTURE, rollback_clone, allow_full_copy=False)
            rollback_clone.chmod(stat.S_IRUSR | stat.S_IWUSR)
            try:
                s5_boot_cached["install_hosted_opengl"] = _invoke_subleg(
                    "s5a_install_hosted_opengl",
                    s5_dir / "01_install_hosted_opengl",
                    use_native_nvram=False,
                    extra_args=("--target-disk", str(rollback_clone)),
                    skip_passed=False,
                )
                s5_boot_cached["run_hosted_opengl_accel_on"] = _invoke_subleg(
                    "s5b_run_hosted_opengl_accel_on",
                    s5_dir / "02_run_hosted_opengl_accel_on",
                    use_native_nvram=False,
                    extra_args=("--target-disk", str(rollback_clone)),
                    skip_passed=False,
                )
                s5_boot_cached["restore_apple_opengl"] = _invoke_subleg(
                    "s5c_restore_apple_opengl",
                    s5_dir / "03_restore_apple_opengl",
                    use_native_nvram=False,
                    extra_args=("--target-disk", str(rollback_clone)),
                    skip_passed=False,
                )
                s5_boot_cached["rollback_standard_display"] = _invoke_subleg(
                    "s5d_rollback_standard_display",
                    s5_dir / "04_rollback_standard_display",
                    use_native_nvram=False,
                    extra_args=(
                        "--target-disk",
                        str(rollback_clone),
                        "--stock-probe-bin",
                        str(stock_probe),
                    ),
                    skip_passed=False,
                )
                s5_boot_cached["rollback_ati_video_gate"] = _run_s5_ati_video_regression(
                    system_disk=rollback_clone,
                    leg_dir=s5_dir / "05_rollback_ati_video_gate",
                    expected_bin=expected_bin,
                )
                s5_boot_cached["rollback_ati_powerdown"] = _invoke_subleg(
                    "s5e_rollback_ati_powerdown",
                    s5_dir / "06_rollback_ati_powerdown",
                    use_native_nvram=True,
                    extra_args=("--target-disk", str(rollback_clone)),
                    skip_passed=False,
                )
            finally:
                rollback_clone.unlink(missing_ok=True)

        r5f_file = s5_dir / "07_launcher_geometry_and_r100" / "result.json"
        if args.skip_passed and r5f_file.is_file():
            r5f_cached = json.loads(r5f_file.read_text(encoding="utf-8"))
            if r5f_cached.get("verdict") == "PASS":
                print("=== Reusing PASS receipt for 07_launcher_geometry_and_r100 ===", flush=True)
                r5f_launcher = r5f_cached
            else:
                r5f_launcher = _run_s5_launcher_geometry_and_r100_witnesses(
                    s5_dir / "07_launcher_geometry_and_r100"
                )
        else:
            r5f_launcher = _run_s5_launcher_geometry_and_r100_witnesses(
                s5_dir / "07_launcher_geometry_and_r100"
            )
        scenario_receipts["s5_opengl_restore_rollback"] = {
            **s5_boot_cached,
            "launcher_geometry_and_r100": r5f_launcher,
        }

    # ------------------------------------------------------------------
    # Scenario 6: Clean Host & Canonical Fixture Integrity Verification
    # ------------------------------------------------------------------
    reap_report = verify_clean_host_slots()
    (artifacts_root / "ss-reap-list-after.txt").write_text(
        reap_report["raw_output"], encoding="utf-8"
    )
    fixtures_after = verify_canonical_fixtures(compute_sha256=True)
    (artifacts_root / "fixtures-after.json").write_text(
        json.dumps(fixtures_after, indent=2) + "\n", encoding="utf-8"
    )
    if fixtures_after != fixtures_before:
        raise FatalHarnessError(
            f"FATAL-HARNESS: canonical fixtures changed!\n"
            f"before={fixtures_before}\nafter={fixtures_after}"
        )

    master_summary = {
        "verdict": "PASS",
        "generated_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "profile": PROFILE,
        **expected_bin,
        "probes_manifest": probes_manifest,
        "fixtures_before": fixtures_before,
        "fixtures_after": fixtures_after,
        "fixtures_unchanged": True,
        "clean_host_slots": {
            "verdict": reap_report["verdict"],
            "orphans": reap_report["orphans"],
        },
        "scenarios": scenario_receipts,
    }
    summary_path = artifacts_root / "w3_qualification_summary.json"
    summary_path.write_text(
        json.dumps(master_summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"\nWAVE 3 INTEGRATED SHEEPSTATION DISPLAY QUALIFICATION: PASS\n"
        f"  summary: {summary_path}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
