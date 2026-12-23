#!/usr/bin/env python3
"""Packaged SheepStation fresh-install lifecycle, driven through the shared VNC API (#475)."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Callable

from sse2e import (fast_path, imagecmp, observe, phase_profile, rpc, session,
                   shutdown_wait, siliconsheep, uidump, vnc as vnc_driver)
from sse2e.vnc import Vnc
from sse2e import guest_software_update, install_patch_receipt, install_stall
from sse2e.session import powerdown_ack_count, reset_ack_count

import run_newworld


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
# Classic Mac OS gives the menu bar to the front application, and `Special` is the Finder's own
# menu -- the cheapest positive answer to "has control come back to the Finder?".
FINDER_MENU = "Special"
SHEEP = HERE.parent / "tools" / "sheep"
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
PACKAGED_BINARY = (
    REPO / "SheepStation/src-tauri/target/release/bundle/macos/"
    "SheepStation.app/Contents/MacOS/SheepStation"
)
ACTIVE_LAUNCHES: list[tuple[subprocess.Popen[str], Path]] = []
# ss-slot-boot deliberately waits up to 30 minutes for another contributor's
# machine-wide benchmark lease. Keep the outer acceptance deadline just beyond
# that contract: a 60-second deadline can call a healthy queued launch broken,
# while an actual wrapper failure still returns immediately through proc.poll().
PACKAGED_BOOT_LOG_TIMEOUT_SECONDS = 31 * 60.0
# #1046: explicit, documented, behavior-preserving knob for drive_installer()'s own copy-phase
# deadline. Default UNCHANGED (900.0s) -- every existing caller that leaves this env var unset
# behaves exactly as before. See run_native_atapi_install.py's matching NS_E2E_NATIVE_ATAPI_*
# knobs and their shared rationale (a hardcoded, un-overridable timeout is not agent-automatable).
INSTALLER_COPY_TIMEOUT = float(os.environ.get("NS_E2E_INSTALLER_COPY_TIMEOUT", "900.0"))
# drive_installer's shared terminal error for both its deadline and a guest exit; the native
# runner keeps its own copy of this string (INSTALLER_COPY_DEADLINE_ERROR) and disambiguates it.
COPY_DEADLINE_ERROR = "Mac OS installer did not complete within the timeout"
DESKTOP_BOX = (0, 20, 800, 600)
# The combined acceptance VM is fixed at 640x480 and Finder assigns its runtime disc to the next
# free desktop slot in column 2 (measured at row 2 (430, 93)-(498, 137) and row 3 (430, 145)-(498,
# 215) depending on whether another volume occupied row 2). Cover both column-2 slots vertically
# while keeping x strictly left of column-1 fixed-disk icons (x >= 560), so selection paint on a
# fixed-disk icon cannot impersonate whether the optical volume appeared or disappeared.
COMBINED_OPTICAL_ICON_BOX = (425, 85, 505, 215)


# #29: a packaged (SDL3 Console) launch opens no VNC listener. The harness drives the guest over
# the engine's C2.0 RPC input calls and SHM frame snapshots instead; `siliconsheep.PackagedAcceptance`
# `console_owner_pid` is what makes the engine accept them from this process.
RPC_LISTEN = "[RPC] C2.0 server listening at "


def packaged_rpc_socket(log_text: str) -> Path | None:
    """The one RPC endpoint this exact run's log announced, or None when there is not exactly one.

    Two announcements in one log would mean two engines or generations wrote it, so neither can
    be trusted to belong to this launch.
    """
    if log_text.count(RPC_LISTEN) != 1:
        return None
    return rpc.socket_path_from_log(log_text)


def packaged_console(socket_path: Path, *, timeout: float = 20.0):
    """An `RpcConsole` (VNC-compatible click/capture/key surface) on a packaged engine."""
    from sse2e.console_frame import RpcConsole

    return RpcConsole(rpc.RpcClient.connect(socket_path, timeout=timeout), owns_rpc=True)


def wait_for_window_absent(dump_dir: Path, proc: subprocess.Popen[str], title: str,
                           timeout: float = 20.0):
    """Require the guest window to disappear; an RPC acknowledgement is not an unmount."""
    # Two consecutive non-empty snapshots without the window (uidump.wait_window_absent):
    # one snapshot that happened to miss it during a redraw is not a disposal witness.
    try:
        return uidump.wait_window_absent(dump_dir, title, alive=lambda: proc.poll() is None,
                                         timeout=timeout)
    except uidump.WindowAbsenceUnproven as error:
        detail = error.last.render() if error.last is not None else "no guest UI snapshot"
        raise siliconsheep.AcceptanceError(
            f"Finder kept the window {title!r} present:\n{detail}" + f"\n({error})"
        ) from error


def require_new_guest_eject(log_text: str, log_offset: int,
                            ejects_before: int, ejects_after: int) -> None:
    """Reject an eject marker or counter that predates the guest's Command-E."""
    if log_offset < 0 or log_offset > len(log_text):
        raise siliconsheep.AcceptanceError("guest-eject log boundary is outside the boot log")
    if "[ATAPI-MEDIA] guest-ejected" not in log_text[log_offset:]:
        raise siliconsheep.AcceptanceError(
            "guest Command-E produced no new ATAPI ejection event"
        )
    if ejects_after <= ejects_before:
        raise siliconsheep.AcceptanceError(
            "guest_ejects did not increment after guest Command-E "
            f"(before={ejects_before} after={ejects_after})"
        )


def optical_disc_volume_name(snap) -> str | None:
    """The runtime optical disc's volume name, read live from its own Finder window title.

    The disc's root window is left frontmost when the installer quits. Reading the label from the
    live UI (rather than hard-coding it) keeps the acceptance decoupled from any one install CD's
    volume label. Window titles are clean text; only menu entries carry the leading-NUL icon
    indent, so a defensive strip costs nothing. The desktop backdrop is never a disc.
    """
    front = snap.front_window()
    if (front is not None and front.role != "desktop"
            and front.window_class == "document"):
        title = front.title.lstrip("\x00").strip()
        if title:
            return title
    for w in snap.windows:
        if w.role == "desktop" or w.window_class != "document":
            continue
        title = w.title.lstrip("\x00").strip()
        # "untitled" is the installed system volume; the runtime CD is anything else.
        if title and title != "untitled":
            return title
    return None


def _open_document_windows(snap):
    """Finder document windows (disc/folder windows), excluding the desktop backdrop."""
    return [w for w in snap.windows
            if w.role != "desktop" and w.window_class == "document" and w.visible]


def _eject_menu_item(dump_dir: Path):
    """The Special>Eject MenuItem right now, or None if unreadable."""
    try:
        return uidump.find_menu_item(uidump.snapshot(dump_dir, timeout=3.0), "Eject",
                                     menu="Special")
    except (TimeoutError, AssertionError):
        return None


def select_optical_for_eject(vnc: Vnc, dump_dir: Path, proc: subprocess.Popen[str],
                             capture_path: Path, *, deadline_s: float = 90.0):
    """Select the runtime optical disc so Special > Eject targets it; return (item, volume name).

    Special > Eject is enabled by selecting the disc's removable VOLUME ICON. The combined-disk
    desktop can show TWO volumes named the same as the CD (a combined-disk HDD partition AND the
    optical CD), and Finder icons are not introspectable (docs/UI-INTROSPECTION.md 8.1), so we
    cannot pick the CD by name alone. This cycles Finder's desktop selection until the live
    Special menu proves that the removable icon, rather than its same-named fixed-disk sibling,
    owns the selection. Name selection is retained only as a bounded fallback.

    The selection is by Finder Tab (position-free), and the caller then fires the genuine guest
    eject (Command-E). Returns (None, name) if no strategy enabled Eject before the deadline.
    """
    end = time.monotonic() + deadline_s
    optical_name = None

    def _check(label: str):
        vnc.move(450, 450, settle=0.4)
        item = _eject_menu_item(dump_dir)
        en = None if item is None else item.enabled
        print(f"[eject-sweep] {label}: Eject enabled={en}", flush=True)
        return item if (item is not None and item.enabled) else None

    # Close EVERY Finder document window first (Command-Option-W closes them all at once). This is
    # load-bearing: a disc's front WINDOW also enables Special>Eject, but Command-E on a mere
    # front-window only spins the disc down (STOP) and never ejects -- a real eject needs the disc
    # ICON selected. With all windows closed, the desktop is the only selection target, so "Eject
    # enabled" reliably means a removable disk ICON is selected. (super-w would close only the FRONT
    # window and no-op once the desktop is front, leaving the disc windows open.)
    for _ in range(8):
        if time.monotonic() > end or proc.poll() is not None:
            break
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            continue
        optical_name = optical_disc_volume_name(snap) or optical_name
        if _open_document_windows(snap):
            vnc.key("super-alt-w")            # Command-Option-W = close ALL Finder windows
            time.sleep(0.8)
            continue
        break
    print(f"[eject-sweep] optical_name={optical_name!r} windows_closed", flush=True)
    vnc.key("esc")
    vnc.click_when_converged(450, 450)
    vnc.move(450, 450, settle=0.4)
    vnc.capture(str(capture_path))

    # Tab through the desktop icons; only the removable optical CD icon enables Special>Eject (the
    # same-named HDD partition does not), so we converge on the Tab that enables it = CD selected.
    for i in range(1, 30):
        if time.monotonic() > end or proc.poll() is not None:
            break
        vnc.key("tab")
        time.sleep(0.4)
        hit = _check(f"tab{i}")
        if hit is not None:
            vnc.capture(str(capture_path))
            return hit, optical_name

    # Fallback: type-to-select the CD volume name (ambiguous with the HDD namesake; logged).
    if optical_name:
        for attempt in range(1, 4):
            if time.monotonic() > end:
                break
            vnc.key("esc")
            vnc.click_when_converged(450, 450)
            vnc.move(450, 450, settle=0.4)
            vnc.type_text(optical_name, delay=0.06)
            time.sleep(uidump.FINDER_SELECT_SETTLE)
            hit = _check(f"type-select#{attempt}")
            if hit is not None:
                vnc.capture(str(capture_path))
                return hit, optical_name

    vnc.capture(str(capture_path))
    return None, optical_name


def wait_for_guest_desktop_restoration(vnc: Vnc, output: Path, empty: Path,
                                       mounted: Path, proc: subprocess.Popen[str],
                                       timeout: float = 20.0,
                                       box=DESKTOP_BOX) -> float:
    """Require Finder to remove the mounted-disc pixels before host reconciliation."""
    mounted_distance = imagecmp.region_rms(mounted, empty, box)
    if mounted_distance < 2.0:
        raise siliconsheep.AcceptanceError(
            "mounted optical volume did not change the measured guest desktop"
        )
    deadline = time.monotonic() + timeout
    restoration = 0.0
    while time.monotonic() < deadline and proc.poll() is None:
        # The pointer and selection paint share the desktop with the volume icon. Keep both
        # outside the measurement so they cannot impersonate a retained or removed disc.
        vnc.move(450, 450, settle=0.4)
        vnc.capture(str(output))
        current_distance = imagecmp.region_rms(output, empty, box)
        restoration = 1.0 - min(current_distance / mounted_distance, 1.0)
        if restoration >= 0.70:
            return restoration
        time.sleep(0.5)
    raise siliconsheep.AcceptanceError(
        "Finder did not restore the guest desktop after Command-E "
        f"(restoration={restoration:.3f}, required=0.700)"
    )


# #2524: the installer launch's exit RAM image, kept in the stage's own artifacts.
INSTALLER_EXIT_RAM_IMAGE = "installer-ram-exit.bin"
# Opt-out for a timing-sensitive arm; default on. Only "0" disables it.
FAILURE_EVIDENCE_ENV = "NS_E2E_INSTALL_FAILURE_EVIDENCE"
# #2927 C4 stage 4: literal "0" or "1" forwards NS_JIT_JUMP_CACHE_RAM into every launch of the
# journey (installer and target boots), so one binary can run a matched OFF/ON pair; the packaged
# launcher forwards explicit overlays only.  Unset forwards nothing (emulator default: on).  The
# boot log's `[JIT-ILOOKUP-RAM] ram_tgt=` line proves which arm actually ran.
JUMP_CACHE_RAM_ENV = "NS_E2E_INSTALL_JUMP_CACHE_RAM"
# #3245: literal "0" or "1" forwards NS_NW_INSTALLER_PSN_FIX (the exact-code patch that makes
# Mac OS Install's PSLaunchFile publish the launched PSN on every loop exit) into every launch, so
# one binary can run a matched stock/fixed pair.  Unset forwards nothing (emulator default: on).
# The boot log's `[INSTALL-PSN-FIX] summary ... status=` line proves which arm ran and whether the
# patch applied.
INSTALLER_PSN_FIX_ENV = "NS_E2E_INSTALL_PSN_FIX"
INSTALLER_CANARY_ENV = "NS_E2E_INSTALL_CANARY"
# #3218: literal "0" or "1" forwards NS_JIT_JUMP_CACHE_RAM_IR0 (the RAM-target stub's IR=0 arm) the
# same way, so one binary can run a matched pair that differs only in that arm.  Unset forwards
# nothing (emulator default: on).  The boot log's `[JIT-ILOOKUP-RAM] ram_ir0=` line names the arm.
JUMP_CACHE_RAM_IR0_ENV = "NS_E2E_INSTALL_JUMP_CACHE_RAM_IR0"
# #3218 review: both RAM jump-cache switches also forward the literal "verify" (shadow verify mode:
# the stub predicts and the dispatcher grades, nothing is taken).  NS_E2E_INSTALL_EXC_RATE_SAMPLE=1
# forwards NS_EXC_RATE_SAMPLE=1 (once-per-second cumulative exception/sector receipt, default off).
EXC_RATE_SAMPLE_ENV = "NS_E2E_INSTALL_EXC_RATE_SAMPLE"
# #3218 review: a positive integer forwards NS_EXC_LOG_WINDOW (how many deliveries of each exception
# kind print in detail, e.g. which code issues `sc`), for a diagnostic run only.
EXC_LOG_WINDOW_ENV = "NS_E2E_INSTALL_EXC_LOG_WINDOW"
# #3174: literal "0" or "1" forwards NS_JIT_MMIO_PATCH_REACH (MMIO hot-site patching policy) into
# every launch, for a matched fixed/rollback comparison on one binary.  Unset forwards nothing
# (emulator default: reach).  The boot log's `[MMIO-SITE-PATCH] policy=` line names the arm.
MMIO_PATCH_REACH_ENV = "NS_E2E_INSTALL_MMIO_PATCH_REACH"
# #3174: literal "0" or "1" forwards NS_JIT_MMIO_PATCH_RAW_LOAD (patch byte-reversed MMIO loads,
# the lwbrx/lhbrx shape) into every launch, for a matched on/rollback comparison on one binary.
# Unset forwards nothing (emulator default: on).  The boot log's `[MMIO-SITE-PATCH] raw_load=`
# line names the arm.
MMIO_PATCH_RAW_LOAD_ENV = "NS_E2E_INSTALL_MMIO_PATCH_RAW_LOAD"
# #3242: literal "0" or "1" forwards NS_JIT_MMIO_SITE_ID (O(1) site lookup in the MMIO thunk)
# into every launch, for a matched on/rollback comparison on one binary.  Unset forwards nothing
# (emulator default: on).  The boot log's `[MMIO-SITE-PATCH] site_id=` line names the arm.
MMIO_SITE_ID_ENV = "NS_E2E_INSTALL_MMIO_SITE_ID"
# #3174: literal "1" forwards NS_JIT_MMIO_REFUSAL_CENSUS=1 (per refused MMIO site at exit,
# [MMIO-REFUSAL-CENSUS]); pair it with NS_E2E_INSTALL_JIT_FATAL_MAP=1 to name the guest
# instruction.  A diagnostic arm: it adds work on every refused fault, never a timing baseline.
MMIO_REFUSAL_CENSUS_ENV = "NS_E2E_INSTALL_MMIO_REFUSAL_CENSUS"
# #3174 WP6: literal "0" or "1" forwards NS_JIT_XLATE_FAST_HIT (the shortened translated-access hit
# path) into every launch, for a matched on/rollback comparison on one binary.  Unset forwards
# nothing (emulator default: on).  The boot log's `[XLATE] fast hit armed=` line names the arm.
XLATE_FAST_HIT_ENV = "NS_E2E_INSTALL_XLATE_FAST_HIT"
# #3040: an existing absolute directory forwards NS_GUEST_SAMPLER_DIR into every
# launch (passive Mach suspend sampler + 68k r24 spans; zero dispatch observer bits).
GUEST_SAMPLER_DIR_ENV = "NS_E2E_INSTALL_GUEST_SAMPLER_DIR"


def guest_sampler_overlays() -> dict[str, str]:
    """Forward NS_GUEST_SAMPLER_DIR when NS_E2E_INSTALL_GUEST_SAMPLER_DIR names an existing dir."""
    guest_sampler_dir = os.environ.get(GUEST_SAMPLER_DIR_ENV)
    if guest_sampler_dir and os.path.isabs(guest_sampler_dir) and os.path.isdir(guest_sampler_dir):
        return {"NS_GUEST_SAMPLER_DIR": guest_sampler_dir}
    return {}


def installer_failure_evidence(artifacts: Path,
                               image_name: str = INSTALLER_EXIT_RAM_IMAGE) -> dict[str, str]:
    """Exit-time evidence for the installer guest, so a failed copy keeps its state.

    Why (#2524): the installer twice stopped with "Problems were encountered reading the
    source file" and both runs were killed while the alert was up. Without NS_TERM_DUMP a
    SIGTERM skips atexit, so every ATA/ATAPI exit counter was UNPRINTED rather than zero,
    and nothing kept the guest heap or low memory. NS_TERM_DUMP=1 makes the cleanup
    SIGTERM drain the atexit summaries ([TERM-DUMP] ... [DUMP-DONE]); NS_EXIT_RAMDUMP
    writes guest physical RAM [0, RAMSize) to the stage artifacts when the process exits
    (Quit() or that drain). Both are observation only: no emulator work until exit, and
    nine 2026-10-19 install reps ran with them armed (#2524 thread).

    Not covered: a SIGKILL or abort() exit writes neither; the image is the state at EXIT,
    which after a completed guest Shut Down is post-shutdown memory, not the alert.
    Cost: one RAMSize file (256 MiB on the packaged 9.2.2 profile) per installer launch;
    see retire_installer_exit_image for why a passing run deletes it.

    #2502 reuses this for the post-install target boundaries with a per-boundary
    `image_name` (target_exit_ram_image): a post-confirm shutdown stall on 2026-10-20 left no
    RAM image and no exit counters because target boots carried neither flag. Same opt-out.

    #2604/#2524 adds NS_M18_ATA_ACCESS_RING=256: the last 256 ATA taskfile accesses
    (register, value, issuing guest PC, Status and INTRQ pending/asserted before and
    after), printed only at exit, which the TERM-DUMP drain reaches on a timeout SIGTERM.
    It is the context for an [ATA-ERR] irq-cleared-before-iack receipt, and for a parked
    boot it names the last ATA handshake. Not default-on in the emulator because it adds
    ~257 exit lines to every boot; here it costs one bounded record per taskfile access,
    about 6 ns (a 2026-10-23 microbenchmark of the record path: ~0.2 s on a ~30M-access
    target boot, ~2 s on a ~370M-access install), and it never changes a register or IRQ.
    #3110/#3161 note: until #3110 the ring armed block-PC tracking (NS_DOBS_TRACK_PC),
    turning the JIT jump cache off for every boot this runner launched. #3110 split PC
    tracking behind a separate flag, and #3161 retired NS_DOBS_TRACK_PC and
    NS_M18_ATA_ACCESS_RING_PC entirely: the ring now records the exact issuing guest
    instruction PC directly from the active MMIO access path (header `pc_source=access`)
    without arming any dispatch observer bit, so `[JIT-FASTPATH]` stays `LIVE`.
    Its limit: the ring keeps only the newest 256 runs, so on an install killed long after
    the failure it shows idle polling, not the failing command.
    """
    if os.environ.get(FAILURE_EVIDENCE_ENV, "1") == "0":
        return {}
    return {
        "NS_TERM_DUMP": "1",
        "NS_EXIT_RAMDUMP": str(artifacts / image_name),
        "NS_M18_ATA_ACCESS_RING": "256",
    }


def target_exit_ram_image(boundary: str) -> str:
    """The per-boundary exit RAM image name for a packaged target launch (#2502)."""
    return f"{boundary}-ram-exit.bin"


# Printer: ns_ram_image_write() in sheepshaver_glue.cpp, "%s file=%s RAMSize=%08x ...".
# The path may contain spaces, so it ends at " RAMSize=", not at whitespace.
_EXIT_RAMDUMP_LINE = re.compile(
    r"^\[EXIT-RAMDUMP\] file=(?P<file>.+?) RAMSize=.*$", re.MULTILINE)


def retire_installer_exit_image(artifacts: Path, boot_log: Path | None,
                                image_name: str = INSTALLER_EXIT_RAM_IMAGE,
                                reason: str = ("deleted: installer copy and authentic "
                                               "shutdown passed")) -> dict[str, object]:
    """Delete a PASSING installer's exit RAM image and return what it recorded.

    Call this only once the installer copy completed AND its guest shut down authentically.
    Every other outcome (copy FAIL, timeout, shutdown stall, harness error) never reaches
    the call, so the image stays beside the other stage artifacts. Why delete on PASS: the
    image is 256 MiB, a golden journey passes far more often than it fails, and a passing
    copy's memory has no question attached to it; the [EXIT-RAMDUMP] result line is kept in
    the receipt so the run still proves the dump was armed and completed.
    """
    image = artifacts / image_name
    text = ""
    if boot_log is not None:
        try:
            text = boot_log.read_text(errors="replace")
        except OSError:
            text = ""
    matches = [m for m in _EXIT_RAMDUMP_LINE.finditer(text) if m.group("file") == str(image)]
    receipt: dict[str, object] = {
        "path": str(image),
        # In-band: the emulator's own ARMED line for THIS path, not the runner's intent.
        "armedInLog": f"[EXIT-RAMDUMP] ARMED file={image} " in text,
        "exitLine": matches[-1].group(0) if matches else None,
        "retained": False,
    }
    if image.exists():
        receipt["bytes"] = image.stat().st_size
        image.unlink()
        receipt["reason"] = reason
    else:
        receipt["reason"] = "no image on disk (disarmed, or the dump did not run)"
    return receipt


def launch_overlays(dump_dir: Path, *,
                    failure_evidence: Path | None = None,
                    evidence_image: str = INSTALLER_EXIT_RAM_IMAGE,
                    ata_access_ring_limit: int | None = None) -> dict[str, str]:
    """Return matched emulator observers for every process in the install journey.

    `failure_evidence` is the stage artifacts directory: the installer launch passes it
    (#2524), and since #2502 so do the post-install target boundaries, each with its own
    `evidence_image` name. A launch that passes nothing carries neither flag.
    """
    overlays = {
        "NS_INPUT_LOCKOUT": "1",
        "NS_UI_DUMP_DIR": str(dump_dir),
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
    }
    if failure_evidence is not None:
        overlays.update(installer_failure_evidence(failure_evidence, evidence_image))
    if ata_access_ring_limit is not None:
        # Override only the ring and forward zero explicitly across the packaged launcher.
        overlays["NS_M18_ATA_ACCESS_RING"] = str(ata_access_ring_limit)
    if os.environ.get("NS_E2E_INSTALL_UI_AUTH", "0") == "1":
        # The packaged launcher receives only explicit overlays. UI-AUTH alone is
        # enough since #2249 (it no longer needs the selector census); the census is
        # deliberately NOT added, because arming it also arms a JIT chain break at
        # the bridge, which perturbs dispatch for a run that only wants $AF0.
        overlays["NS_UI_AUTH"] = "1"
    if os.environ.get("NS_E2E_INSTALL_IDLE_STAT", "0") == "1":
        # The packaged launcher forwards explicit overlays only. Carry the
        # completed-idle witness into each guest, including installer relaunches,
        # so a missing UI reply can be paired with a live in-guest checkpoint.
        overlays["NS_IDLE_STAT"] = "1"
    atapi_dma = os.environ.get("NS_E2E_INSTALL_ATAPI_DMA")
    if atapi_dma in ("0", "1"):
        # #2524 explicit override. Packet DMA is default ON (2026-10-24), so this
        # overlay is only needed to force an arm: the packaged launcher forwards
        # explicit overlays only, so =0 forwards the PIO-only rollback
        # NS_M18_ATAPI_DMA=0 and =1 forwards =1 into every launch of the journey
        # (installer and target boots). Unset forwards nothing (device default).
        overlays["NS_M18_ATAPI_DMA"] = atapi_dma
    installer_psn_fix = os.environ.get(INSTALLER_PSN_FIX_ENV)
    if installer_psn_fix in ("0", "1"):
        overlays["NS_NW_INSTALLER_PSN_FIX"] = installer_psn_fix   # #3245 stock/fixed arms
    if os.environ.get(INSTALLER_CANARY_ENV) == "1":
        # The slot only forwards explicit overlays. The whole preset paces the ROM's
        # VBL-driven Ticks through the device clock; moving tick_func alone misses them.
        overlays.update(NS_TIME_MODE="deterministic", NS_VIRT_TICK_UNITS="400000",
                        NS_GUEST_CLOCK="host")
    content_reuse = os.environ.get("NS_E2E_INSTALL_JIT_CONTENT_REUSE")
    if content_reuse in ("0", "1", "shadow"):
        # #2601: the packaged launcher forwards explicit overlays only, so an arm of the
        # default-off JIT content reuse must be named here to reach the installer and
        # target boots. Unset forwards nothing (emulator default: off). The boot log's
        # `[JIT-CONTENT-REUSE] requested=` receipt proves which arm actually ran.
        overlays["NS_JIT_CONTENT_REUSE"] = content_reuse
    jump_cache_ram = os.environ.get(JUMP_CACHE_RAM_ENV)
    if jump_cache_ram in ("0", "1", "verify"):
        overlays["NS_JIT_JUMP_CACHE_RAM"] = jump_cache_ram   # #2927 C4 stage 4 matched pairs
    jump_cache_ram_ir0 = os.environ.get(JUMP_CACHE_RAM_IR0_ENV)
    if jump_cache_ram_ir0 in ("0", "1", "verify"):
        overlays["NS_JIT_JUMP_CACHE_RAM_IR0"] = jump_cache_ram_ir0   # #3218 matched pairs
    if os.environ.get(EXC_RATE_SAMPLE_ENV) == "1":
        overlays["NS_EXC_RATE_SAMPLE"] = "1"   # #3218 review: exact copy-window cut
    exc_log_window = os.environ.get(EXC_LOG_WINDOW_ENV, "")
    if exc_log_window.isdigit() and int(exc_log_window) > 0:
        overlays["NS_EXC_LOG_WINDOW"] = exc_log_window   # #3218 review: diagnostic detail only
    mmio_patch_reach = os.environ.get(MMIO_PATCH_REACH_ENV)
    if mmio_patch_reach in ("0", "1"):
        overlays["NS_JIT_MMIO_PATCH_REACH"] = mmio_patch_reach   # #3174 fixed/rollback arms
    mmio_patch_raw_load = os.environ.get(MMIO_PATCH_RAW_LOAD_ENV)
    if mmio_patch_raw_load in ("0", "1"):
        overlays["NS_JIT_MMIO_PATCH_RAW_LOAD"] = mmio_patch_raw_load   # #3174 raw-load arms
    mmio_site_id = os.environ.get(MMIO_SITE_ID_ENV)
    if mmio_site_id in ("0", "1"):
        overlays["NS_JIT_MMIO_SITE_ID"] = mmio_site_id   # #3242 site-id arms
    if os.environ.get(MMIO_REFUSAL_CENSUS_ENV) == "1":
        overlays["NS_JIT_MMIO_REFUSAL_CENSUS"] = "1"   # #3174 refused-site census
    xlate_fast_hit = os.environ.get(XLATE_FAST_HIT_ENV)
    if xlate_fast_hit in ("0", "1"):
        overlays["NS_JIT_XLATE_FAST_HIT"] = xlate_fast_hit   # #3174 WP6 on/rollback arms
    overlays.update(guest_sampler_overlays())   # #3040 passive cycle sampler
    if os.environ.get("NS_E2E_INSTALL_KEY_TRACE", "0") == "1":
        # #2502 capture: a stuck Command key turned the harness Power press into the ROM
        # MicroBug NMI. These two traces show whether a 0x37 key-up left the host
        # ([input] VNC key up) and what the guest KeyMap held around the press ([KEYPATH]).
        # Default off: NS_ADB_KEY_TRACE also dumps the keyboard driver once per run.
        overlays["NS_VNC_INPUT_TRACE"] = "1"
        overlays["NS_ADB_KEY_TRACE"] = "1"
    if os.environ.get("NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP", "0") == "1":
        # #2513 verification: the 3 golden boots whose ATI card read gap 1
        # (00ffd000) were packaged target boots of this journey, and none had
        # the #2509 overrun map, so no malformed IB address was recorded. The
        # packaged launcher forwards explicit overlays only; carry the map into
        # each launch. The PM4 observer it needs is bound by the product
        # profile's NS_M18_ATI_PM4_2D=1; check `[ATI-PM4-OVERRUN] armed` per boot.
        overlays["NS_ATI_PM4_OVERRUN_MAP"] = "1"
    if os.environ.get("NS_E2E_INSTALL_JIT_FATAL_MAP", "0") == "1":
        # Packaged launches forward only these explicit overlays. Carry the
        # compile-time crash receipt across installer relaunches; otherwise an
        # ambient flag in the driver cannot reach the emulator that faults.
        overlays["NS_JIT_FATAL_MAP"] = "1"
    if os.environ.get("NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE", "0") == "1":
        # The packaged launcher ignores ambient emulator flags. Carry this
        # one-shot branch witness into each relaunch so a late copy fault can
        # name the immediate indirect transfer before a wild fetch slide.
        overlays["NS_JIT_GAP_TARGET_ONCE"] = "1"
    if os.environ.get("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", "0") == "1":
        # This exact-word native probe must reach the owned packaged guest;
        # ambient emulator flags do not cross the Console launch boundary.
        # On a copy timeout cleanup sends SIGTERM to the exact lease-owned
        # emulator. Drain its atexit summary instead of losing the no-fault
        # receipt with the ordinary signal exit.
        overlays["NS_JIT_POINTER_CHASE_ONCE"] = "1"
        overlays["NS_TERM_DUMP"] = "1"
    target_words = os.environ.get("NS_E2E_INSTALL_JIT_TARGET_WORDS_SIGNATURE", "")
    target_quiet = os.environ.get("NS_E2E_INSTALL_JIT_TARGET_WORDS_QUIET", "0")
    target_ring = os.environ.get("NS_E2E_INSTALL_JIT_TARGET_WORDS_ENTRY_RING", "0")
    if target_words or target_quiet != "0" or target_ring != "0":
        words = target_words.split(",") if target_words else []
        if (not 9 <= len(words) <= 16 or
                any(re.fullmatch(r"0x[0-9a-fA-F]{8}", word) is None for word in words) or
                target_quiet != "1" or target_ring != "1"):
            raise siliconsheep.AcceptanceError(
                "installer JIT target-entry arm requires 9..16 exact 0x-prefixed "
                "PPC words and explicit QUIET=1 ENTRY_RING=1"
            )
        # TARGET_WORDS matches compile-time PPC bytes, not a prior run's
        # relocated code address. The fatal entry ring needs no follower, but
        # the JIT parser requires one, so pin it to the matched entry itself.
        # Only these explicit packaged selectors cross into each guest.
        overlays["NS_JIT_TARGET_WORDS"] = ",".join(words)
        overlays["NS_JIT_TARGET_WORDS_FOLLOW"] = "0"
        overlays["NS_JIT_TARGET_WORDS_QUIET"] = "1"
        overlays["NS_JIT_TARGET_WORDS_ENTRY_RING"] = "1"
    interp_range = os.environ.get("NS_E2E_INSTALL_JIT_INTERP_RANGE", "0")
    if interp_range != "0":
        if interp_range != "0044de10-0044de48":
            raise siliconsheep.AcceptanceError(
                "installer operand arm accepts only JIT block range 0044de10-0044de48"
            )
        # #2107: the JIT tests the block leader, not each interior PC. The
        # retained fault block begins at de10, so a de34-only range would leave
        # its de3c load native and hide the requested pre-handler operands.
        overlays["NS_JIT_INTERP_RANGE"] = interp_range
    trace_pc = os.environ.get("NS_E2E_INSTALL_DECODE_TRACE_PC", "0")
    if trace_pc != "0":
        if trace_pc != "0044de3c":
            raise siliconsheep.AcceptanceError(
                "installer operand arm accepts only decode-trace PC 0044de3c"
            )
        if interp_range != "0044de10-0044de48":
            raise siliconsheep.AcceptanceError(
                "installer operand trace requires JIT block range 0044de10-0044de48"
            )
        overlays["NS_M18_DECODE_TRACE"] = "0x0044de3c:r7,r10,r9"
    if os.environ.get("NS_E2E_STORAGE_IO_PROFILE", "0") != "0":
        # Installation crosses several authentic shutdown/relaunch boundaries. Put the
        # observer on each emulator instead of inheriting it only in this Python driver,
        # otherwise an absent ATAPI dump could be mistaken for zero CD traffic.
        overlays["NS_STORAGE_IO_PROFILE"] = "1"
    phase_ledger_enabled = os.environ.get("NS_E2E_INSTALL_PHASE_LEDGER", "0") != "0"
    detailed_phase_profile = os.environ.get("NS_E2E_INSTALL_JIT_PROFILE", "0") != "0"
    if detailed_phase_profile and not phase_ledger_enabled:
        raise siliconsheep.AcceptanceError(
            "installer detailed JIT profile requires NS_E2E_INSTALL_PHASE_LEDGER=1"
        )
    if phase_ledger_enabled:
        # The RPC ledger adds no generated block counters. It freezes aggregate
        # JIT/coherence work at the same semantic Start/Quit boundaries as the
        # copy timer, avoiding conclusions from a phase-biased host sample.
        overlays["NS_JIT_PHASE_LEDGER"] = "1"
        # Phase-local backend deltas require the backend's syscall clocks. Arm
        # them as one observer bundle; otherwise a live CD/disk would correctly
        # make the ledger unqualified and a caller could mistake absence for zero.
        overlays["NS_STORAGE_IO_PROFILE"] = "1"
        if detailed_phase_profile:
            # Reuse the same RPC Start/Quit boundary, but opt into generated-entry and
            # fallback topology. This is intrusive attribution, never a timing arm.
            overlays["NS_JIT_PROFILE"] = "1"
    indexed = os.environ.get("NS_E2E_INSTALL_INVALIDATION_INDEXED")
    if indexed is not None:
        if indexed not in {"0", "2"}:
            raise siliconsheep.AcceptanceError(
                "NS_E2E_INSTALL_INVALIDATION_INDEXED must be explicit mode 0 or 2"
            )
        # Keep treatment provenance explicit on every authentic relaunch. The copy-phase
        # runner compares the legacy exhaustive path (0) with the already-tested block and
        # chain indexes (2); an ambient JIT variable would make the two arms indistinguishable.
        overlays["NS_JIT_INVALIDATION_INDEXED"] = indexed
    if os.environ.get("NS_E2E_INSTALL_INVALIDATION_SHADOW", "0") != "0":
        if indexed != "2":
            raise siliconsheep.AcceptanceError(
                "installer invalidation shadow audit requires explicit indexed mode 2"
            )
        overlays["NS_JIT_INVALIDATION_SHADOW_AUDIT"] = "1"
    if os.environ.get("NS_E2E_INSTALL_NO_HEARTBEAT", "0") != "0":
        overlays["NS_JIT_NO_HEARTBEAT"] = "1"
    if os.environ.get("NS_E2E_INSTALL_MMIO_SITE_BINARY_SEARCH", "0") != "0":
        # Forward the already-existing default-off lookup discriminator through
        # the packaged launcher explicitly; an ambient JIT variable would make
        # a control and mechanism arm indistinguishable in the boot record.
        overlays["NS_JIT_MMIO_SITE_BINARY_SEARCH"] = "1"
    if os.environ.get("NS_E2E_INSTALL_MMIO_SITE_CENSUS", "0") != "0":
        # Forward through the production launcher; accepting an ambient JIT
        # variable could turn a silent no-op into supposed site-address evidence.
        overlays["NS_JIT_MMIO_SITE_CENSUS"] = "1"
    if os.environ.get("NS_E2E_INSTALL_MMIO_SITE_DIRECT", "0") != "0":
        # The prototype is a cumulative arm: retain the already-verified sorted
        # metadata lookup, then guard the resolved ATA Data region underneath it.
        overlays["NS_JIT_MMIO_SITE_BINARY_SEARCH"] = "1"
        overlays["NS_JIT_MMIO_SITE_DIRECT"] = "1"
    progress_hwm = os.environ.get("NS_E2E_INSTALL_PROGRESS_HWM")
    if progress_hwm is not None:
        if progress_hwm != "0":
            raise siliconsheep.AcceptanceError(
                "installer progress-HWM discriminator accepts only explicit value 0"
            )
        overlays["NS_M18_PROGRESS_HWM"] = "0"
    if os.environ.get("NS_E2E_INSTALL_JIT_NATIVE_MAP", "0") != "0":
        sample_seconds = int(os.environ.get("NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", "0"))
        if not 1 <= sample_seconds <= 600:
            raise siliconsheep.AcceptanceError(
                "installer native-map attribution requires "
                "NS_E2E_INSTALL_HOST_SAMPLE_SECONDS=1..600"
            )
        overlays["NS_JIT_NATIVE_MAP"] = str(
            dump_dir.parent / "artifacts" / "jit-native-map.tsv"
        )
    return overlays


def resolve_asset(name: str) -> Path:
    completed = subprocess.run(
        [str(SHEEP), "resolve", name], cwd=REPO, text=True, capture_output=True,
    )
    if completed.returncode != 0:
        raise siliconsheep.AcceptanceError((completed.stderr or completed.stdout).strip())
    return Path(completed.stdout.strip()).resolve()


def create_request(path: Path, iso: Path) -> None:
    path.write_text(json.dumps({
        "name": "Mac OS 9.2.2 Packaged Acceptance",
        "romPath": "",
        "ramMb": 256,
        "osTarget": "macos9",
        "machineTarget": "newworld",
        "diskMode": "existing",
        "diskSizeGb": 0,
        "diskPath": str(iso),
        "cdPath": "",
        "screen": "win/640/480",
        "targetDiskMode": "create",
        "targetDiskSizeGb": 2,
        "targetDiskPath": "",
        "storageTopology": "legacy-combined-v1",
    }, indent=2) + "\n")


def wait_for_initial_dialog(dump_dir: Path, proc: subprocess.Popen[str], timeout: float = 90.0):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            last = uidump.snapshot(dump_dir, timeout=3.0)
            dialog = last.front_dialog()
            if dialog is not None:
                return last, dialog
        except Exception:
            pass
        time.sleep(0.5)
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(f"initialization dialog did not appear:\n{detail}")


def wait_for_no_dialog(dump_dir: Path, proc: subprocess.Popen[str], timeout: float = 90.0):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            last = uidump.snapshot(dump_dir, timeout=3.0)
            if last.front_dialog() is None:
                return last
        except Exception:
            pass
        time.sleep(0.5)
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(f"dialog did not clear:\n{detail}")


def wait_for_installer_quit(dump_dir: Path, proc: subprocess.Popen[str],
                            timeout: float = 30.0) -> None:
    """Require two live Finder snapshots after clicking the installer's final Quit.

    Quit can expose Finder before the installer has finished releasing its modal state.
    Requesting guest powerdown in that transition confounds a completed copy with a
    shutdown failure, so wait for the Finder menu and no visible installer window.
    This confirms UI ownership only; it does not certify heap integrity or shutdown.
    """
    deadline = time.monotonic() + timeout
    consecutive = 0
    last = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            last = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            consecutive = 0
            continue
        menus = [menu.title for menu in last.menu_bar.menus] if last.menu_bar else []
        installer_windows = last.find(title="Install Macintosh Software", visible=True)
        if FINDER_MENU in menus and not last.modal_active and not installer_windows:
            consecutive += 1
            if consecutive >= 2:
                return
        else:
            consecutive = 0
        time.sleep(0.5)
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(
        f"installer Quit did not hand control back to Finder:\n{detail}"
    )


def held_click_dialog_item(vnc: Vnc, snap, dialog, *, text: str) -> None:
    """Activate a measured classic dialog item with a guest-observable held press."""
    if not snap.clickable(dialog):
        raise AssertionError(f"dialog {dialog.title!r} not clickable right now")
    item = uidump.find_item(dialog, type="button", text=text)
    if not item.enabled:
        raise AssertionError(f"item {item.text!r} is disabled")
    # PACK2DLOG's classic modal loop can sample both VNC button edges in one guest poll and
    # observe no click. Hold across multiple 90.9 Hz input polls so the real Dialog Manager
    # consumes the press; the following UIDUMP still decides whether the action succeeded.
    vnc.held_click(*item.rect.center)


def confirm_initialize(vnc: Vnc, dump_dir: Path, proc: subprocess.Popen[str]) -> None:
    deadline = time.monotonic() + 20.0
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            time.sleep(0.3)
            continue
        dialog = snap.front_dialog()
        if dialog is not None:
            screen_width = int(snap.raw.get("screen", {}).get("width", 640))
            button = next((item for item in dialog.items
                           if item.type == "button" and item.text == "Continue"
                           and 0 <= item.rect.left < screen_width), None)
            if button is not None:
                held_click_dialog_item(vnc, snap, dialog, text="Continue")
                return
            # A NewWorld pointer target converges through relative ADB reports. If the first
            # press landed while it was still moving, the original unreadable-disk dialog remains
            # authoritative; retry its visible Initialize button instead of timing out on a sink.
            initialize = next((item for item in dialog.items
                               if item.type == "button" and item.text == "Initialize"
                               and 0 <= item.rect.left < item.rect.right <= screen_width), None)
            if initialize is not None:
                held_click_dialog_item(vnc, snap, dialog, text="Initialize")
                time.sleep(1.0)
                continue
        time.sleep(0.3)
    raise siliconsheep.AcceptanceError("disk initialization confirmation did not appear")


def finder_open_and_wait(vnc: Vnc, dump_dir: Path, proc: subprocess.Popen[str],
                         name: str, *, window_title: str | None = None, attempts: int = 3,
                         require_front_window: bool = False, failure_dir: Path | None = None,
                         record: list | None = None, container_reissue: int = 0,
                         siblings: tuple[str, ...] = ()):
    """Open a Finder desktop item, retrying only while the named window is still absent.

    Thin wrapper over the shared convergent primitive; converts its TimeoutError into this
    suite's AcceptanceError so acceptance reporting stays uniform. `failure_dir`, `record`,
    `container_reissue` and `siblings` are the #2519 opt-ins (see uidump.finder_open_and_wait);
    their defaults leave every existing caller's behaviour unchanged.
    """
    try:
        return uidump.finder_open_and_wait(
            vnc, dump_dir, name, window_title=window_title, attempts=attempts,
            timeout=10.0, require_front_window=require_front_window,
            alive=lambda: proc.poll() is None, failure_dir=failure_dir, record=record,
            container_reissue=container_reissue, siblings=siblings)
    except TimeoutError as e:
        raise siliconsheep.AcceptanceError(str(e)) from e


def visible_buttons(snap) -> dict[str, object]:
    front = snap.front_window()
    if front is None:
        return {}
    screen = snap.raw.get("screen", {})
    width = int(screen.get("width", 640))
    height = int(screen.get("height", 480))
    return {
        item.text: item for item in front.items
        if item.type == "button" and item.enabled and item.text
        and 0 <= item.rect.left < item.rect.right <= width
        and 20 <= item.rect.top < item.rect.bottom <= height
    }


def build_storage_attribution(frozen: dict[str, object]) -> dict[str, object]:
    """Describe measured domains without pretending they partition wall time."""
    platform = frozen.get("platform")
    if not isinstance(platform, dict):
        raise siliconsheep.AcceptanceError("installer phase ledger omitted platform data")
    if (platform.get("frozen") is not True
            or platform.get("qualified") is not True
            or platform.get("monotonic") is not True
            or platform.get("coverage") != "phase-local-storage-cumulative-delta"
            or platform.get("hostThreadCpuClockValid") is not True):
        raise siliconsheep.AcceptanceError(
            f"installer storage attribution is not qualified: {platform}"
        )
    backend = platform.get("backend")
    if not isinstance(backend, dict):
        raise siliconsheep.AcceptanceError("installer phase ledger omitted backend data")
    expected = backend.get("expectedMask")
    qualified = backend.get("qualifiedMask")
    required_numbers = {
        "hostThreadCpuNs": platform.get("hostThreadCpuNs"),
        "readNs": backend.get("readNs"),
        "writeNs": backend.get("writeNs"),
        "expectedMask": expected,
        "qualifiedMask": qualified,
    }
    if (backend.get("observerArmed") is not True or not isinstance(expected, int)
            or isinstance(expected, bool) or expected <= 0 or qualified != expected):
        raise siliconsheep.AcceptanceError(
            f"installer backend observer did not cover every live source: {backend}"
        )
    for name, value in required_numbers.items():
        if not isinstance(value, int) or isinstance(value, bool) or value < 0:
            raise siliconsheep.AcceptanceError(
                f"installer phase ledger {name} must be a non-negative integer"
            )
    read_ns = backend["readNs"]
    write_ns = backend["writeNs"]
    thread_cpu_ns = platform["hostThreadCpuNs"]
    return {
        "classification": "overlapping-observations-not-an-exclusive-partition",
        "emulatorThreadCpuNs": thread_cpu_ns,
        "hostStorageElapsedNs": read_ns + write_ns,
        "hostStorageReadNs": read_ns,
        "hostStorageWriteNs": write_ns,
        "relationship": (
            "storage elapsed is host-monotonic time around synchronous syscalls; "
            "thread CPU is CPU consumed by the emulator thread. Waiting can appear "
            "only in the former and syscall CPU can appear in both, so do not add or subtract them"
        ),
        "unclassified": {
            "status": "UNKNOWN",
            "includes": ["guest execution", "JIT machinery", "emulated device work", "idle/wait"],
            "reason": (
                "available counters are causal work indicators, not mutually exclusive clocks"
            ),
        },
    }


def drive_installer(vnc: Vnc, dump_dir: Path, proc: subprocess.Popen[str],
                    artifacts: Path, timeout: float = INSTALLER_COPY_TIMEOUT,
                    emulator_pid: int | None = None,
                    boot_log: Path | None = None,
                    source_volume_title: str = "Mac OS 9.2.2",
                    deadline_observer: Callable[[float, float], None] | None = None,
                    phase_observer: Callable[[dict[str, object]], None] | None = None,
                    read_boot_log: Callable[[], str] | None = None,
                    ) -> dict[str, object]:
    """Advance a classic Mac OS installer by semantic buttons, never blind coordinates.

    The 9.2.2 screen grammar is live-verified. Other callers must supply their
    authenticated source-volume title; any different installer state remains an
    unrecognized-state failure until its own UI evidence is reviewed.
    """
    deadline = time.monotonic() + timeout
    if deadline_observer is not None:
        deadline_observer(deadline - timeout, deadline)
    # Failure receipts used to lose Start and the last UI state: completion-only
    # timing cannot distinguish wizard cost from a copy interrupted by a guest cap.
    # These observations authorize no input and prove no copied bytes or completion.
    def observe(event: str, state: dict[str, object] | None = None) -> None:
        if phase_observer is None:
            return
        try:
            phase_observer({"event": event, "monotonic": time.monotonic(),
                            "epoch": time.time(), "state": state})
        except Exception as exc:
            # Optional evidence must not change the original action/error contract.
            print(f"installer timing observation unavailable: {exc}", file=sys.stderr)

    observe("phase-entry", {"startedMonotonic": deadline - timeout,
                            "deadlineMonotonic": deadline, "timeoutSeconds": timeout})
    started = False
    start_transition_observed = False
    launch_transition_deadline = time.monotonic() + 30.0
    seen: set[str] = set()
    step = 0
    # #3245 early hint (log only): the post-Start signature and when it last changed.
    hint_signature: str | None = None
    hint_since = 0.0
    hint_logged = False
    hint_asr_seen = False
    copy_start_ns: int | None = None
    copy_start_utc: str | None = None
    copy_start_processes: dict[int, dict[str, object]] | None = None
    host_sample: phase_profile.HostSample | None = None
    phase_client: rpc.RpcClient | None = None
    phase_start_stats: dict[str, str] | None = None
    phase_ledger_enabled = os.environ.get("NS_E2E_INSTALL_PHASE_LEDGER", "0") != "0"
    detailed_phase_profile = os.environ.get("NS_E2E_INSTALL_JIT_PROFILE", "0") != "0"
    sample_seconds = int(os.environ.get("NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", "0"))
    if sample_seconds < 0 or sample_seconds > 600:
        raise siliconsheep.AcceptanceError(
            "NS_E2E_INSTALL_HOST_SAMPLE_SECONDS must be 0..600"
        )

    def start_host_sample() -> None:
        nonlocal host_sample
        if host_sample is not None or not sample_seconds:
            return
        if emulator_pid is None:
            raise siliconsheep.AcceptanceError(
                "installer host sampling requires the exact emulator PID"
            )
        host_sample = phase_profile.HostSample.start(
            emulator_pid, sample_seconds, artifacts / "installer-host-sample.txt"
        )
    # This is a soft deadline: the check runs before a snapshot that can block for up to
    # five seconds, so a terminal observation can legitimately complete after `deadline`.
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=5.0)
        except TimeoutError:
            # Restore/custom installer code can monopolize the guest briefly. A missing sample is
            # not a state transition; the journey-wide deadline and process status stay authoritative.
            time.sleep(0.5)
            continue
        front = snap.front_window()
        buttons = visible_buttons(snap)
        signature = f"{front.title if front else ''}|{','.join(sorted(buttons))}"
        state = {"signature": signature, "frontTitle": front.title if front else None,
                 "buttons": sorted(buttons), "modalActive": snap.modal_active,
                 "snapshotNonce": snap.raw.get("nonce"),
                 "guestTicks": snap.raw.get("ticks")}
        observe("semantic-sample", state)
        if started and not start_transition_observed and "Start" not in buttons:
            # A changed post-click UI is a transition, not a byte-progress witness.
            observe("post-start-state-observed", state)
            start_transition_observed = True
        if started and not hint_logged:
            # #3245: the driver-update stall sits on the Cancel-only sheet and never reaches
            # Apple Software Restore. Say so once when that has lasted a generous bound, so a
            # long run's log names it before the deadline. Logging only: no input, no early
            # stop, no timeout change; the deadline and the post-stop classifier still decide.
            now = time.monotonic()
            if front is not None and "Apple Software Restore" in front.title:
                hint_asr_seen = True
            if signature != hint_signature:
                hint_signature, hint_since = signature, now
            elif (not hint_asr_seen and set(buttons) == {"Cancel"}
                  and now - hint_since >= install_stall.DRIVER_UPDATE_HINT_SECONDS):
                print(f"installer copy stage: Cancel-only sheet unchanged for "
                      f"{now - hint_since:.0f} s and Apple Software Restore not seen; this "
                      f"matches the #3245 driver-update stall so far (logged only; the copy "
                      f"deadline still decides)", flush=True)
                hint_logged = True
        if signature not in seen:
            seen.add(signature)
            step += 1
            (artifacts / f"installer-step-{step:02d}.txt").write_text(snap.render() + "\n")
            vnc.capture(str(artifacts / f"installer-step-{step:02d}.png"))
            print(f"installer step {step}: {signature}", flush=True)

        if "Quit" in buttons:
            copy_end_ns = time.monotonic_ns()
            if copy_start_ns is None:
                raise siliconsheep.AcceptanceError(
                    "Mac OS installer exposed Quit without an observed Start action"
                )
            if host_sample is not None:
                # The duration is a collection ceiling, not a promise that the installer will
                # remain busy that long. Stop at the same semantic Quit boundary as the phase
                # ledger so a fast copy cannot turn complete attribution into a timeout.
                host_sample.request_boundary_stop()
            timing: dict[str, object] = {
                "startHostNs": copy_start_ns,
                "endHostNs": copy_end_ns,
                "seconds": (copy_end_ns - copy_start_ns) / 1_000_000_000.0,
                "startedUtc": copy_start_utc,
                "completedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
            }
            observe("copy-completed", timing)
            if phase_client is not None:
                stop_stats = phase_profile.request_and_wait(
                    phase_client, phase_profile.PROFILE_STOP, "frozen"
                )
                frozen = json.loads(phase_profile.read_frozen_profile(phase_client))
                expected_coverage = (
                    "jit-chain-entry" if detailed_phase_profile else "semantic-ledger-only"
                )
                if (frozen.get("state") != "frozen"
                        or frozen.get("coverage") != expected_coverage):
                    raise siliconsheep.AcceptanceError(
                        f"installer phase ledger did not freeze a lightweight interval: "
                        f"{frozen}"
                    )
                ledger_path = artifacts / "installer-jit-phase-ledger.json"
                ledger_path.write_text(json.dumps(frozen, indent=2, sort_keys=True) + "\n")
                timing["jitPhaseLedger"] = {
                    "path": str(ledger_path),
                    "startGeneration": (phase_start_stats or {}).get(
                        "cache_generation", ""
                    ),
                    "stopGeneration": stop_stats.get("cache_generation", ""),
                    # Aggregate work counters span cache generations safely;
                    # retain the transition so paired arms must match it. Native
                    # address maps, unlike this ledger, require one generation.
                    "generationStable": frozen.get("generationStable"),
                    "elapsedSeconds": frozen.get("elapsedSeconds"),
                    "jitWork": frozen.get("jitWork"),
                    "platform": frozen.get("platform"),
                }
                timing["attribution"] = build_storage_attribution(frozen)
                phase_client.close()
                phase_client = None
            if emulator_pid is not None and copy_start_processes is not None:
                end_processes = run_newworld._host_processes()
                cpu = run_newworld._interval_process_cpu(
                    copy_start_processes, end_processes, float(timing["seconds"])
                )
                start_cpu = float(copy_start_processes.get(emulator_pid, {}).get(
                    "cpu_seconds", 0.0))
                end_cpu = float(end_processes.get(emulator_pid, {}).get(
                    "cpu_seconds", start_cpu))
                timing["emulatorPid"] = emulator_pid
                timing["emulatorCpuSeconds"] = max(0.0, end_cpu - start_cpu)
                timing["emulatorCpuPercent"] = cpu.get(emulator_pid, 0.0)
                timing["topUnrelatedCpu"] = run_newworld._top_other_consumers(
                    end_processes, cpu, emulator_pid
                )
            if host_sample is not None:
                host_sample.finish_boundary_stop(timeout=8.0)
                timing["hostSample"] = {
                    "path": str(host_sample.output),
                    "command": host_sample.command,
                    "startedMonotonic": host_sample.started_monotonic,
                    "endedMonotonic": host_sample.ended_monotonic,
                    "seconds": sample_seconds,
                    "semanticRegion": "first active installer progress state",
                    "stoppedAtSemanticBoundary": True,
                }
            (artifacts / "installer-copy-phase.json").write_text(
                json.dumps(timing, indent=2) + "\n"
            )
            print(f"installer copy phase: {timing['seconds']:.6f}s", flush=True)
            vnc.click_when_converged(*buttons["Quit"].rect.center)
            wait_for_installer_quit(dump_dir, proc)
            timing["quitFinderUtc"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
            print("installer Quit: Finder reclaimed the menu in two live snapshots", flush=True)
            return timing
        if "Agree" in buttons:
            vnc.click_when_converged(*buttons["Agree"].rect.center)
            time.sleep(2.0)
            continue
        if "Start" in buttons:
            observe("Start-advertised", state)
            if phase_ledger_enabled:
                if read_boot_log is not None:
                    log_text = read_boot_log()
                elif boot_log is not None:
                    log_text = boot_log.read_text(errors="replace")
                else:
                    raise siliconsheep.AcceptanceError(
                        "installer phase ledger requires the authoritative boot log")
                endpoint = rpc.socket_path_from_log(log_text)
                if endpoint is None:
                    raise siliconsheep.AcceptanceError(
                        "installer boot log omitted the RPC endpoint"
                    )
                phase_client = rpc.RpcClient.connect(endpoint)
                phase_start_stats = phase_profile.request_and_wait(
                    phase_client, phase_profile.PROFILE_START, "active"
                )
            vnc.click_when_converged(*buttons["Start"].rect.center)
            observe("Start-action-submitted", state)
            started = True
            copy_start_ns = time.monotonic_ns()
            copy_start_utc = datetime.now(timezone.utc).isoformat(timespec="seconds")
            if emulator_pid is not None:
                copy_start_processes = run_newworld._host_processes()
                if emulator_pid not in copy_start_processes:
                    raise siliconsheep.AcceptanceError(
                        "packaged emulator PID disappeared at installer Start boundary"
                    )
            time.sleep(2.0)
            continue
        if "Select" in buttons:
            # Destination chooser: the only writable disk is the freshly initialized target;
            # the installer source is hardware-locked. The on-disk System-tree check still
            # proves this selection after installation rather than trusting the UI state.
            vnc.click_when_converged(*buttons["Select"].rect.center)
            time.sleep(2.0)
            continue
        if "Continue" in buttons:
            # Before Start this advances Welcome/Read Me/License/Destination. Afterwards it is
            # the supported "cannot update disk drivers" warning acknowledged in #446's live run.
            vnc.click_when_converged(*buttons["Continue"].rect.center)
            time.sleep(2.0)
            continue
        if "Stop" in buttons and started:
            start_host_sample()
            time.sleep(2.0)
            continue
        if started and set(buttons) == {"Cancel"}:
            # Standard installer progress sheet: Cancel plus a custom progress control whose
            # status text is drawn rather than exposed by Backend A.
            start_host_sample()
            time.sleep(2.0)
            continue
        if started and not buttons:
            # The installer's custom progress window is not representable by Backend A and
            # appears as a degenerate/suspect document. Screenshots remain the visual sensor;
            # completion becomes semantic again when Quit appears.
            time.sleep(2.0)
            continue
        if (started and set(buttons) == {"OK"} and front is not None
                and front.window_class == "dialog"
                and any(window.window_class == "dialog" and
                        any(item.type == "button" and item.text == "Stop"
                            for item in window.items)
                        for window in snap.windows if window is not front)):
            # The Restore error text is custom drawn and Backend A reports no live text.
            # An OK-only alert over the active Stop sheet is a terminal copy error, so
            # retain the captured screenshot and fail with the actual stage named.
            raise siliconsheep.AcceptanceError(
                f"installer error dialog during copy; "
                f"screenshot={artifacts / f'installer-step-{step:02d}.png'}; "
                "dialog text unavailable to UI dump"
            )
        if front is not None and "Install Macintosh Software" in front.title:
            time.sleep(1.0)
            continue
        if (not started and front is not None and front.title == source_volume_title
                and not buttons and time.monotonic() < launch_transition_deadline):
            # The Finder source window can briefly retake front during the installer's
            # multi-process launch. It is a transition only: require the installer to return
            # within a tight bound rather than accepting Finder as progress or failing at a sink.
            time.sleep(1.0)
            continue
        raise siliconsheep.AcceptanceError(
            f"installer reached an unrecognized state:\n{snap.render()}\nbuttons={list(buttons)}"
        )
    raise siliconsheep.AcceptanceError(COPY_DEADLINE_ERROR)


def installer_patch_receipt(boot_log: Path, copy_outcome: str | None) -> dict[str, object]:
    """Judge this journey's installer boot's #3245 patch receipt (sse2e/install_patch_receipt).

    This legacy journey installs only universal 9.2.2 (iso-922; it waits for osVersion 0x0922),
    always through the packaged launcher, and `boot_log` here is the post-initialisation
    relaunch that runs Mac OS Install. The slot's `launch` record beside it supplies the
    resolved emulator env. A fault returns a verdict-less record, which the PASS point treats as
    unmeasured (a failure unless opted out).
    """
    try:
        text = boot_log.read_text(errors="replace") if boot_log.is_file() else None
        launch = boot_log.parent / "launch"
        launch_text = launch.read_text(errors="replace") if launch.is_file() else None
        receipt = install_patch_receipt.judge(text, install_patch_receipt.build_context(
            guest_release="922", copy_stage_outcome=copy_outcome, launch_text=launch_text,
            environ=os.environ, packaged=True, runner="run_siliconsheep_install"))
        print(install_patch_receipt.summary(receipt), file=sys.stderr)
        return receipt
    except Exception as exc:
        print(f"installer patch receipt unavailable: {exc}", file=sys.stderr)
        return {"verdict": None, "error": str(exc)}


def installer_patch_failure(receipt: dict[str, object]) -> str | None:
    """Named failure for an otherwise passing journey; see installer_patch_receipt."""
    if receipt.get("verdict") is None:
        if os.environ.get(install_patch_receipt.OPT_OUT_ENV) == "0":
            return None
        return ("installer patch receipt was not judged (see stderr); "
                f"see {install_patch_receipt.ISSUE}")
    return install_patch_receipt.failure(receipt)


def classify_copy_failure(vm_home: Path, proc: subprocess.Popen[str], boot_log: Path,
                          artifacts: Path, deadline: float | None) -> dict[str, object] | None:
    """Name a failed copy stage of this legacy journey (#3245, sse2e/install_stall.py).

    The [ATA] exit counters the classifier needs print only in the NS_TERM_DUMP exit drain, so
    a still-running installer is SIGTERMed first by its exact lease PID -- the same signal
    cleanup_active_launches() sends moments later, only earlier. Reporting only: the caller
    re-raises the same failure (exit 3); any fault here yields no verdict instead of a new error.
    """
    try:
        observed = time.monotonic()
        alive = proc.poll() is None
        if alive and deadline is not None and observed >= deadline:
            outcome = "copy-deadline-expired"
        elif not alive and deadline is not None:
            outcome = ("guest-exited-before-copy-deadline" if observed < deadline
                       else "guest-exit-observed-after-copy-deadline")
        else:
            outcome = "runner-error"
        stop: dict[str, object] = {"performed": False}
        if alive:
            stop = {"performed": True,
                    **capture_on_timeout(managed_emulator_pid(vm_home), proc)}
        text = boot_log.read_text(errors="replace") if boot_log.is_file() else None
        verdict = install_stall.classify(install_stall.collect(artifacts, text, outcome))
        # #3245 review: record the patch receipt for a failing copy too; never acted on here.
        patch = installer_patch_receipt(boot_log, outcome)
        (artifacts / "installer-copy-verdict.json").write_text(
            json.dumps({**verdict, "bootLog": str(boot_log), "stop": stop,
                        "installerPatchReceipt": patch}, indent=2) + "\n")
        print(install_stall.summary(verdict), file=sys.stderr)
        for line in install_stall.explanation(verdict):
            print(line, file=sys.stderr)
        return verdict
    except Exception as exc:
        print(f"installer copy verdict unavailable: {exc}", file=sys.stderr)
        return None


def wait_for_packaged_boot_log(
    vm_home: Path,
    proc: subprocess.Popen[str],
    timeout: float = PACKAGED_BOOT_LOG_TIMEOUT_SECONDS,
):
    """SheepStation consumes wrapper stderr itself; use its authoritative last_run link."""
    link = vm_home / "last_run.log"
    direct_log = vm_home / "boot.log"
    logs_dir = (vm_home / "logs").resolve()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and proc.poll() is None:
        if link.exists():
            try:
                resolved = link.resolve(strict=True)
            except OSError:
                # The slot wrapper replaces this convenience symlink between runs. During that
                # tiny window strict realpath can report ENOENT or EINVAL; neither is a lifecycle
                # result, so retry until the new authoritative boot.log resolves.
                pass
            else:
                if resolved.name == "boot.log" or (
                    resolved.parent == logs_dir
                    and resolved.suffix == ".log"
                    and resolved.is_file()
                ):
                    return resolved
        elif direct_log.is_file():
            return direct_log
        time.sleep(0.1)
    return None


def wait_for_new_packaged_boot_log(vm_home: Path, previous: Path,
                                   proc: subprocess.Popen[str],
                                   timeout: float = PACKAGED_BOOT_LOG_TIMEOUT_SECONDS,
                                   *,
                                   expected_generation: int = 2) -> Path | None:
    """Wait for the next boot log or post-restart generation in the active boot log.

    For a fresh launch (`expected_generation=1`), the slot wrapper or supervisor publishes
    a distinct new boot.log (`current != previous`). Under same-process restart, the same
    boot.log is appended across generations; this wait authenticates the in-process machine
    reset (`[RESTART] machine reset/rebind complete`) for the expected generation.
    """
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and proc.poll() is None:
        current = wait_for_packaged_boot_log(vm_home, proc, timeout=1.0)
        if current is not None:
            if current != previous:
                return current
            if expected_generation >= 2:
                try:
                    text = current.read_text(errors="replace")
                except OSError:
                    text = ""
                if text.count("[RESTART] machine reset/rebind complete") >= (expected_generation - 1):
                    return current
        time.sleep(0.1)
    return None


wait_for_packaged_restart_boot_log = wait_for_new_packaged_boot_log


def post_restart_slice(log_text: str) -> str:
    """Return the text slice belonging to the post-restart generation.

    In same-pid restart, multiple generations share one boot.log. Slicing
    after the latest '[RESTART] machine reset/rebind complete' ensures assertions
    like [SYSV] corroborate the restarted generation rather than falsely passing
    on stale markers from earlier generations.
    """
    marker = "[RESTART] machine reset/rebind complete"
    parts = log_text.split(marker)
    if len(parts) < 2:
        return ""
    return parts[-1]


def lease_env_home(lease_text: str) -> str | None:
    """The last ``HOME=`` token on a slot lease's ``env=`` line, or None.

    ss-slot-boot.sh writes that line as ``${ENV_ALL[*]}``: space-joined and UNQUOTED. So it is
    split on whitespace, not with shlex -- a disk path with an apostrophe (#2653 names the disk
    after the Mac: "Ken's Test Mac 9.dsk") made shlex raise "No closing quotation" and abort the
    install journey after a successful install. Not established: a HOME containing whitespace
    still cannot be recovered from this line (it never could; the bundle id is a slug).
    """
    env_line = next((line[4:] for line in lease_text.splitlines() if line.startswith("env=")), "")
    homes = [token.split("=", 1)[1] for token in env_line.split() if token.startswith("HOME=")]
    return homes[-1] if homes else None


def _direct_command_owns_prefs(command: str, prefs_candidates: tuple[str, ...]) -> bool:
    if command.count(" --config ") != 1:
        return False
    before, _, after = command.partition(" --config ")
    if not before:
        return False
    first_token = before.split()[0]
    if Path(before).name != "SheepShaver" and Path(first_token).name != "SheepShaver":
        return False
    return any(
        after == prefs or (after.startswith(prefs) and after[len(prefs)].isspace())
        for prefs in prefs_candidates
    )


def managed_emulator_lease(vm_home: Path) -> tuple[int, Path | None]:
    """The live emulator PID for this VM HOME, and its slot run directory if slot-managed.

    Checks active slot leases first, then direct-Rust `<vm_home>/launch-receipt.json` and
    live `SheepShaver --config <vm_home>/prefs` processes.
    """
    wanted = vm_home.resolve()
    slots_root = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots"))
    for lease in slots_root.glob("slot*/lease"):
        text = lease.read_text(errors="replace")
        if "label=siliconsheep" not in text:
            continue
        home = lease_env_home(text)
        if home is None or Path(home).resolve() != wanted:
            continue
        rundir = next((Path(line.split("=", 1)[1]) for line in text.splitlines()
                       if line.startswith("rundir=") and line.split("=", 1)[1]), None)
        for line in text.splitlines():
            if line.startswith("emu_pid="):
                pid = int(line.split("=", 1)[1])
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    continue
                return pid, rundir

    prefs_candidates = tuple(dict.fromkeys([
        str(wanted / "prefs"),
        str(vm_home.absolute() / "prefs"),
    ]))
    receipt_path = wanted / "launch-receipt.json"
    if receipt_path.is_file() and not receipt_path.is_symlink():
        try:
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            receipt = None
        if (isinstance(receipt, dict) and receipt.get("schema") == 1
                and receipt.get("vmId") == wanted.name
                and type(receipt.get("emulatorPid")) is int
                and receipt["emulatorPid"] > 1):
            pid = receipt["emulatorPid"]
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                pid = 0
            if pid:
                proc_cmd = subprocess.run(
                    ["ps", "-p", str(pid), "-o", "command="],
                    capture_output=True, text=True, errors="replace", timeout=30,
                )
                if proc_cmd.returncode == 0 and _direct_command_owns_prefs(
                        proc_cmd.stdout.strip(), prefs_candidates):
                    return pid, None

    listing = subprocess.run(
        ["ps", "-Ao", "pid=,args="],
        capture_output=True, text=True, errors="replace", timeout=30,
    )
    if listing.returncode == 0:
        for line in listing.stdout.splitlines():
            pid_text, _, args = line.strip().partition(" ")
            if not pid_text.isdigit():
                continue
            if _direct_command_owns_prefs(args.lstrip(), prefs_candidates):
                return int(pid_text), None

    raise siliconsheep.AcceptanceError("could not find packaged VM's slot-owned emulator PID")


def managed_emulator_pid(vm_home: Path) -> int:
    return managed_emulator_lease(vm_home)[0]


def await_restart(
    vm_home: Path,
    proc: subprocess.Popen[str],
    reader: "run_newworld.OutputReader",
    emu_pid: int | None,
    wanted: int,
    ordinal: str,
) -> None:
    """Wait for authentic same-PID guest Restart.

    Reports what it saw rather than only that it did not see `vm-samepid-restarted`.
    The supervisor emits `vm-samepid-restarted` (or `restarted`), or the emulator logs
    `[RESTART] machine reset/rebind complete` inside the active boot.log.
    """
    accepted_events = ("restarted", "vm-samepid-restarted")
    deadline = time.monotonic() + 120.0
    while time.monotonic() < deadline:
        events = siliconsheep.parse_events(reader.text())
        restart_events = sum(
            event.get("event") in accepted_events
            for event in events
        )
        if restart_events >= wanted:
            return

        boot_log = wait_for_packaged_boot_log(vm_home, proc, timeout=0.05)
        if boot_log is not None and boot_log.is_file():
            try:
                text = boot_log.read_text(errors="replace")
            except OSError:
                text = ""
            if text.count("[RESTART] machine reset/rebind complete") >= wanted:
                return

        if proc.poll() is not None:
            raise siliconsheep.AcceptanceError(
                f"packaged supervisor exited instead of relaunching ({ordinal} Restart); "
                f"supervisor exit={proc.returncode} events={summarize_events(events)}"
            )
        time.sleep(0.2)
    if emu_pid is None:
        emu_state = "not signalled (guest-driven Restart)"
    else:
        try:
            os.kill(emu_pid, 0)
            emu_state = f"pid {emu_pid} still alive"
        except ProcessLookupError:
            # It died but the supervisor never called it a restart: the exit code in the
            # `stopped` event below is then the whole answer.
            emu_state = f"pid {emu_pid} gone"
    events = siliconsheep.parse_events(reader.text())
    raise siliconsheep.AcceptanceError(
        f"packaged supervisor did not report {ordinal} Restart relaunch; "
        f"emulator {emu_state}; events={summarize_events(events)}"
    )


def summarize_events(events: list) -> str:
    """Event stream as `name(code=N)` in order -- the `stopped` code is the discriminator."""
    if not events:
        return "<none>"
    parts = []
    for event in events:
        name = event.get("event", "?")
        if "code" in event:
            name += f"(code={event['code']})"
        elif "detail" in event:
            name += f"({event['detail']})"
        parts.append(name)
    return ", ".join(parts)


# The packaged authentic-shutdown bound before #2502; it stays the base of the progress wait.
PACKAGED_SHUTDOWN_BASE_S = 90.0
# After a timed-out wait, how long the exact emulator gets to finish its NS_TERM_DUMP drain
# (exit counters, the exit [POWER-RECEIPT] and a 256 MiB RAM image) before cleanup takes over.
TIMEOUT_CAPTURE_WAIT_S = 120.0


class ShutdownTimeout(siliconsheep.AcceptanceError):
    """An authentic Shut Down that did not exit inside its progress-aware bound (#2502).

    `wait` is the shutdown_wait.WaitResult (verdict FAIL or UNMEASURED) and `capture` what the
    timeout capture did, or None when it was not requested. Subclassing AcceptanceError keeps
    every existing handler scoring it as a failure unless it opts into the UNMEASURED verdict.
    """

    def __init__(self, message: str, wait: shutdown_wait.WaitResult,
                 capture: dict[str, object] | None) -> None:
        super().__init__(message)
        self.wait = wait
        self.capture = capture


class GuestSoftwareUpdateStall(ShutdownTimeout):
    """A ShutdownTimeout carrying the guest Software Update signature (#3011).

    Still a ShutdownTimeout (and so an AcceptanceError): every existing handler keeps failing
    the run unless it opts into UNMEASURED(guest-software-update-running). What changes is the
    message, which names the guest condition and the one-line grep instead of "timed out".
    """


def capture_on_timeout(emulator_pid: int, proc: subprocess.Popen[str],
                       wait_s: float = TIMEOUT_CAPTURE_WAIT_S) -> dict[str, object]:
    """SIGTERM the exact lease-owned emulator and wait for its exit drain (#2502).

    Why: the stalled guest's state is only worth anything while the process is alive. With
    NS_TERM_DUMP armed the SIGTERM drains the atexit summaries ([TERM-DUMP] ... [DUMP-DONE]),
    prints the emulator's exit [POWER-RECEIPT] and, with NS_EXIT_RAMDUMP, writes the guest RAM
    image -- all describing the stalled state rather than whatever a later cleanup sees.
    This is the same exact-PID SIGTERM cleanup_active_launches() already sends; it only moves
    it to the moment of the timeout. Never a name-based kill. Without NS_TERM_DUMP the
    emulator still exits, but the drain lines are absent: UNPRINTED, not zero.
    """
    record: dict[str, object] = {"signal": "SIGTERM", "emulatorPid": emulator_pid,
                                 "waitBoundS": wait_s}
    started = time.monotonic()
    try:
        os.kill(emulator_pid, signal.SIGTERM)
    except ProcessLookupError:
        record["sent"] = False
        record["note"] = "emulator already gone"
        return record
    record["sent"] = True
    try:
        record["supervisorExitCode"] = proc.wait(timeout=wait_s)
        record["exited"] = True
    except subprocess.TimeoutExpired:
        record["exited"] = False
    record["seconds"] = round(time.monotonic() - started, 1)
    return record


def stop_authentically(vm_home: Path, proc: subprocess.Popen[str], *,
                       boot_log: Path | None = None,
                       capture: bool = False, owned_pid=None,
                       read_boot_log: Callable[[], str] | None = None) -> shutdown_wait.WaitResult:
    """Request the guest's own Shut Down and wait for it, extending only on in-band progress.

    The base bound is unchanged (90 s); the extension rule, the progress definition and the
    UNMEASURED rule live in sse2e/shutdown_wait.py (#2502). `boot_log` defaults to the
    rundir named by the same slot lease that supplies the PID. With `capture=True` a timeout
    SIGTERMs that exact emulator and waits for its exit drain before raising, so the evidence
    describes the stalled guest. A timeout always raises ShutdownTimeout; an exit is returned
    to the caller's own exit-code check below.
    """
    if owned_pid is None:
        emulator_pid, rundir = managed_emulator_lease(vm_home)
    else:
        emulator_pid, rundir = owned_pid(), None
    if boot_log is not None:
        log = boot_log
    elif rundir is not None:
        log = rundir / "boot.log"
    else:
        try:
            resolved = (vm_home / "last_run.log").resolve(strict=True)
            log = resolved if resolved.is_file() else None
        except OSError:
            log = None
    # Explicit measurement callers can supply a reader that refuses a replaced log.
    tail = (shutdown_wait.TextTail(read_boot_log) if read_boot_log is not None
            else shutdown_wait.LogTail(log))
    os.kill(emulator_pid, signal.SIGUSR1)
    result = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(proc), read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(PACKAGED_SHUTDOWN_BASE_S))
    if result.timed_out:
        # #3011/#3012: judge the log as it stands AT the timeout, before capture_on_timeout's
        # SIGTERM adds our own teardown lines; the shared predicate refuses any crash or $AF0
        # error. Any other timeout keeps its own text.
        try:
            at_timeout = (read_boot_log() if read_boot_log is not None
                          else log.read_text(errors="replace") if log else "")
        except OSError:
            at_timeout = ""
        excuse = guest_software_update.stall_excuse(at_timeout, timed_out=True, exit_code=None)
        record = capture_on_timeout(owned_pid() if owned_pid else emulator_pid, proc) if capture else None
        if excuse.granted:
            report = guest_software_update.scan(at_timeout)
            raise GuestSoftwareUpdateStall(
                f"{guest_software_update.explain(report, excuse)} [{result.error_text()}]",
                result, record)
        raise ShutdownTimeout(result.error_text(), result, record)
    if result.exit_code != 0:
        raise siliconsheep.AcceptanceError(
            f"packaged launch supervisor exited {result.exit_code}")
    return result


def cleanup_active_launches() -> None:
    """Best-effort scoped cleanup that runs before Python waits on reader/reactor threads."""
    for live_proc, vm_home in ACTIVE_LAUNCHES:
        if live_proc.poll() is not None:
            continue
        emulator_pid = None
        try:
            emulator_pid = managed_emulator_pid(vm_home)
            os.kill(emulator_pid, signal.SIGUSR1)
            live_proc.wait(timeout=20.0)
            continue
        except (OSError, subprocess.TimeoutExpired, siliconsheep.AcceptanceError):
            pass
        # A guest modal can prevent the Power-key shutdown dialog from completing. Terminating
        # only the outer Python supervisor leaves its slot wrapper/emulator orphaned on the VNC
        # port, poisoning the next isolated run. Kill only the exact lease-owned emulator PID,
        # then let the wrapper unwind its lease and supervisor normally.
        if emulator_pid is not None:
            try:
                os.kill(emulator_pid, signal.SIGTERM)
                live_proc.wait(timeout=10.0)
                continue
            except (OSError, subprocess.TimeoutExpired):
                pass
        live_proc.terminate()
        try:
            live_proc.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            live_proc.kill()


def assistant_still_owns_machine(snap) -> bool:
    """Does Mac OS Setup Assistant still own the machine, as of this snapshot?

    Positive identification, deliberately. Its own title is one signal but not a sufficient one:
    the assistant fronts an UNTITLED window too, and while it holds a modal it starves the idle
    hook that publishes these dumps. The other two signals cover that without over-reaching --
    a system-modal dialog is up, or the menu bar is not the Finder's. Classic Mac OS gives the
    menu bar to the front application, and only the Finder has `Special`.

    An empty menu list means the dump could not read one, which is not evidence of ownership
    or of completion. Lifecycle handoff separately requires assistant_finder_ready().
    """
    if snap.find(title="Mac OS Setup Assistant"):
        return True
    if snap.modal_active:
        return True
    menus = [m.title for m in snap.menu_bar.menus] if snap.menu_bar else []
    return bool(menus) and FINDER_MENU not in menus


def alert_is_awaiting_acknowledgement(snap) -> bool:
    """Is an alert up in front, waiting for its default button?

    Identified structurally rather than by `modalActive`, which reads False in the very dumps
    whose guest [APP] log line for the same moment says `modal=1`.

    The assistant's own main window is excluded by its title: only the alert it raises is
    untitled. Callers must already have established that the assistant owns the machine; a
    background app's stray alert is not ours to answer.
    """
    front = snap.front_window()
    if front is None or not front.is_dialog or front.title:
        return False
    screen_width = int(snap.raw.get("screen", {}).get("width", 640))
    return any(
        item.type == "button" and item.enabled
        and 0 <= item.rect.left < item.rect.right <= screen_width
        for item in front.items
    )


def assistant_is_gathering_system_information(snap) -> bool:
    """True only for Setup Assistant's positively identified initialization state."""
    windows = snap.find(title="Mac OS Setup Assistant")
    return any(
        item.type == "staticText"
        and "gathering system information" in (item.text or "").lower()
        for window in windows for item in window.items
    )


# Consecutive evidence-earned presses before we call the modal genuinely stuck. Each one is
# justified by the log showing the modal still up after the previous press, so this bounds a
# converging retry rather than rationing a blind one.
MAX_MODAL_RETURNS = 12


def log_has_assistant_modal_after(boot_log: Path, offset: int) -> bool:
    """Whether the authoritative log positively observed Setup Assistant's quit modal."""
    with boot_log.open("rb") as source:
        source.seek(offset)
        tail = source.read().decode(errors="replace")
    return any(
        "frontApp='Mac OS Setup Assistant' modal=1" in line and "title=''" in line
        for line in tail.splitlines()
    )


def quit_first_boot_assistant(vnc: Vnc, dump_dir: Path,
                              proc: subprocess.Popen[str], boot_log: Path,
                              appearance_timeout: float | None = None,
                              timeout: float = 90.0, *, required: bool = True) -> None:
    # Backend A may expose a background process's empty menus/window list while
    # Assistant still owns input. Authenticate the foreground around each read;
    # repeated unreadable or background samples cannot authorize Restart.
    with uidump.foreground_snapshots():
        _quit_first_boot_assistant(vnc, dump_dir, proc, boot_log,
                                   appearance_timeout, timeout, required=required)


def assistant_finder_ready(snap) -> bool:
    """Positive foreground handoff, never absence of an Assistant window."""
    owner = getattr(snap, "foreground_process", None)
    menus = {m.title for m in snap.menu_bar.menus} if snap.menu_bar else set()
    return (owner is not None and owner.named("Finder") and
            owner.type_hex == "464e4452" and owner.signature_hex == "4d414353" and
            {"File", FINDER_MENU} <= menus and not snap.modal_active and
            getattr(snap, "front_window_is_dialog_record", None) is False and
            not snap.find(title="Mac OS Setup Assistant"))


def _quit_first_boot_assistant(vnc: Vnc, dump_dir: Path,
                              proc: subprocess.Popen[str], boot_log: Path,
                              appearance_timeout: float | None = None,
                              timeout: float = 90.0, *, required: bool = True) -> None:
    """Leave the first-boot Setup Assistant at Finder before exercising Power-key lifecycle.

    Classic Mac OS asks every foreground application to quit before showing its Shut Down/Restart
    dialog. On a fresh 9.2.2 install the Setup Assistant owns the menu bar, so a Power-key request
    first raises *its* "Are you sure you want to quit?" alert. Treating that alert as the power
    dialog makes the lifecycle harness press the wrong shortcut and park forever. Drive the real
    app-owned Cmd-Q/Quit path over VNC, then require that its windows genuinely disappear.

    `required=False` is for media that do not launch the assistant at all. The imported 9.2.2
    source (`macos922-import-source.dsk`) has no Mac OS Setup Assistant entry in its Startup
    Items folder: catalog read 2026-10-03, Startup Items CNID 567 holds only "AirPort Setup
    Assistant", and the app sits in Assistants. Boots of that medium never show it, so on
    that medium "did not appear" is not a failure. Absence is accepted only with positive
    evidence: the whole appearance window passed with the guest alive, at least one UI snapshot
    succeeded without the assistant, no app event ever named the assistant, and the final
    fresh snapshot qualifies frontmost Finder with File/Special and no modal/DialogRecord. Anything weaker still raises.
    """
    # Finder READY precedes the delayed Startup Item: the retained 2026-10-05
    # golden boot saw READY at tick 2784 and Assistant at 4117 (22.2s later).
    # A separate 20s appearance cutoff therefore rejected a real first boot.
    # Required first boots share the existing 90s convergence budget across
    # appearance AND quit; do not reset it when the Assistant appears. This
    # replaces the former 20s + 90s allowance, without extending the stage.
    # Optional media retain their 20s absence observation. Waiting alone never
    # licenses input or proves that an Assistant has quit.
    started = time.monotonic()
    convergence_deadline = started + timeout if required else None
    if appearance_timeout is None:
        appearance_timeout = timeout if required else 20.0
    appearance_deadline = started + appearance_timeout
    if convergence_deadline is not None:
        appearance_deadline = min(appearance_deadline, convergence_deadline)
    absent_snapshots = 0
    absent_finder_ready = False
    while time.monotonic() < appearance_deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=min(3.0, appearance_deadline-time.monotonic()))
        except TimeoutError:
            absent_finder_ready = False
            # Setup Assistant briefly monopolizes the guest between Finder READY and its window.
            # The idle-hook sensor being unavailable in that interval is expected, not success.
            time.sleep(0.3)
            continue
        if time.monotonic() >= appearance_deadline or proc.poll() is not None:
            absent_finder_ready = False
            continue
        if snap.find(title="Mac OS Setup Assistant"):
            break
        absent_snapshots += 1
        absent_finder_ready = assistant_finder_ready(snap)
        time.sleep(0.3)
    else:
        if not required and proc.poll() is None and absent_snapshots > 0:
            # A request issued just before the appearance deadline can finish after it and
            # invalidate the last sample. Observe the entire window, then spend one explicit
            # three-second verification budget on current foreground ownership. Historical
            # Finder or an unanswered request still cannot authorize lifecycle input.
            try:
                final = uidump.snapshot(dump_dir, timeout=3.0)
                absent_finder_ready = proc.poll() is None and assistant_finder_ready(final)
            except TimeoutError:
                absent_finder_ready = False
            text = boot_log.read_text(errors="replace")
            events = [e for e in map(observe.parse_app, text.splitlines()) if e is not None]
            last = events[-1] if events else None
            # #1897: with extensions loaded (the hybrid VM default), faceless background apps
            # (Control Strip Extension, Application Switcher, FBC Indexing Scheduler) briefly
            # become "front", so the LATEST event need not be Finder. The evidence that still
            # holds: the assistant never appeared in ANY app event, Finder has been frontmost
            # and non-modal, and nothing is modal now.
            assistant_seen = any(e.app == "Mac OS Setup Assistant" for e in events)
            finder_seen = any(e.app == "Finder" and not e.modal for e in events)
            if (absent_finder_ready and last is not None and not last.modal and finder_seen
                    and not assistant_seen):
                print(f"[ASSISTANT] absent: no Mac OS Setup Assistant within "
                      f"{appearance_timeout:.0f}s ({absent_snapshots} snapshots), Finder "
                      f"seen frontmost, latest app {last.app!r} non-modal; this medium does "
                      f"not launch it", flush=True)
                return
        # Raise rather than return False. Every one of the seven call sites discarded the
        # boolean, so this failure was unreportable by construction: the run carried on into
        # the Power-key lifecycle with the assistant still owning the menu bar, and surfaced
        # two minutes later as "packaged supervisor did not report Restart relaunch" -- a
        # message naming the supervisor for something the guest did.
        raise siliconsheep.AcceptanceError(
            f"Setup Assistant did not appear within {appearance_timeout:.0f}s of Finder readiness"
        )

    # Quitting the assistant is a CONVERGENCE, not a fixed exchange, because two things vary
    # from run to run. Cmd-Q is sometimes dropped on the VNC input path -- one run sat for 30s
    # with no alert at all -- and quitting can raise more than one alert: an "are you sure"
    # confirmation, then a save-changes alert. Pressing one button once and then only watching
    # for the window to vanish parked two separate runs whose Mac OS install had already
    # succeeded, which is the expensive part of this journey thrown away by its cheapest step.
    #
    # So: keep pressing whatever default button is genuinely on screen, re-issuing Cmd-Q when no
    # alert is up, until the assistant is actually gone. Backend A reports several of these
    # buttons at bogus off-screen rects (Don't Save at left=16845, and the assistant's own
    # "Go Ahead" default at 16717, on a 1152-wide screen), so the on-screen guard is what keeps
    # this bound to the real alert. Bind to the default button rather than its label: the live
    # pixels say "Quit" where Backend A can expose the unexpanded DITL text as "OK".
    deadline = (convergence_deadline if convergence_deadline is not None
                else time.monotonic() + timeout)
    # The assistant publishes its window before an initialization worker finishes.
    # Cmd-Q during the positively identified "gathering system information" state
    # can race that worker; the 9.2.2 guest then jumped through invalid RAM after
    # exactly four injected quit keys. Wait for the authentic state transition
    # instead of treating window appearance as readiness to accept commands.
    busy_deadline = min(deadline, time.monotonic() + 60.0)
    last_quit_request = 0.0
    last_modal_return = 0.0
    modal_returns = 0
    gone_confirmations = 0

    def press_default_button() -> None:
        """Accept the modal's default button, spending one earned press.

        vncdotool names the Return keysym "enter". Using the prose name "return" sent no
        guest KeyEvents in a preserved failing run, leaving the quit modal open.
        """
        nonlocal modal_returns, last_modal_return
        if time.monotonic() >= deadline or proc.poll() is not None:
            raise siliconsheep.AcceptanceError("Assistant input exceeded the original convergence budget")
        if modal_returns >= MAX_MODAL_RETURNS:
            raise siliconsheep.AcceptanceError(
                f"Setup Assistant's quit modal stayed up after "
                f"{MAX_MODAL_RETURNS} default-button presses"
            )
        # Another acknowledgement needs a fresh foreground-qualified Assistant
        # alert; historical APP lines cannot certify the keyboard receiver.
        vnc.key("enter")
        last_modal_return = time.monotonic()
        modal_returns += 1

    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(dump_dir, timeout=min(3.0, deadline-time.monotonic()))
        except TimeoutError:
            # APP lines name the current execution context, not authenticated
            # foreground ownership. A missing reply cannot earn Return even
            # after our Cmd-Q: another app may now own the keyboard.
            gone_confirmations = 0
            time.sleep(0.3)
            continue
        if time.monotonic() >= deadline or proc.poll() is not None:
            break
        # ProcessManager qualification binds this UI to its actual foreground
        # owner. R13's three empty menu lists were only unknown observations;
        # require three positive Finder looks before handing off to lifecycle.
        if assistant_finder_ready(snap):
            gone_confirmations += 1
            if gone_confirmations >= 3:
                return
            time.sleep(0.7)
            continue
        gone_confirmations = 0
        owner = getattr(snap, "foreground_process", None)
        if owner is None or not owner.named("Mac OS Setup Assistant"):
            time.sleep(0.3)
            continue
        if assistant_is_gathering_system_information(snap):
            if time.monotonic() >= busy_deadline:
                raise siliconsheep.AcceptanceError(
                    "Setup Assistant remained in system-information initialization"
                )
            time.sleep(0.5)
            continue
        now = time.monotonic()
        if alert_is_awaiting_acknowledgement(snap) and last_quit_request > 0.0:
            # The alert our Cmd-Q raised is up and waiting. Answer it with Return, the
            # authentic default-button command.
            #
            # This used to locate the default button in the dump and click its rect. The
            # button IS found -- the captured dump from the failing run flags OK as default at
            # an on-screen rect -- and clicking it for 90s did not dismiss the alert, which
            # sat up for 196 log frames. The dump's item geometry and text come from the
            # STATIC DITL template, not the live dialog: its two staticText items still read
            # '^0' and '^1', the unexpanded placeholders. An unexpanded ^1 is the known tell
            # that these are resource bytes rather than what is on screen, so the rect is not
            # reliably where the live button is.
            #
            # Return needs no rect. It IS the default-button command, and it is what worked at
            # PR #948, when the alert starved the idle hook so no dump arrived and this
            # fallback ran. Once dumps kept flowing, the code moved onto the click path and
            # this one became unreachable.
            if now - last_modal_return >= 2.5:
                press_default_button()
        elif now - last_quit_request >= 6.0:
            vnc.key("super-q")
            last_quit_request = now
        time.sleep(0.3)
    # Say what was on screen when we gave up. Both times this failed, the message named a
    # deadline while the answer was in the pixels and the last dump -- and recovering that
    # cost a full 20-minute reinstall each time.
    detail = ""
    try:
        vnc.capture(str(dump_dir / "assistant-quit-giveup.png"))
        detail = "\n" + uidump.snapshot(dump_dir, timeout=5.0).render()
    except Exception:
        detail = "\n(no guest UI snapshot at give-up)"
    raise siliconsheep.AcceptanceError(
        f"Setup Assistant did not return control to Finder after {modal_returns} "
        f"default-button presses; screen saved to {dump_dir / 'assistant-quit-giveup.png'}"
        f"{detail}"
    )


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def inspect_installed_target(disk: Path, ordinal: int, home: Path,
                             artifacts: Path, label: str) -> dict[str, object]:
    home.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "HOME": str(home)}

    def run(*args: str) -> subprocess.CompletedProcess[str]:
        completed = subprocess.run(args, env=env, text=True, capture_output=True)
        if completed.returncode != 0:
            raise siliconsheep.AcceptanceError(
                f"{' '.join(args)} failed: {(completed.stderr or completed.stdout).strip()}"
            )
        return completed

    mounted = run("hmount", str(disk), str(ordinal))
    try:
        system = run("hls", "-1", ":System Folder").stdout.splitlines()
        apple_menu = run("hls", "-1", ":System Folder:Apple Menu Items").stdout.splitlines()
    finally:
        run("humount")
    required = {"Finder", "System", "Mac OS ROM"}
    missing = sorted(required - set(system))
    if missing or len(system) < 30 or len(apple_menu) < 13:
        raise siliconsheep.AcceptanceError(
            f"installed-target discriminator failed: missing={missing}, "
            f"system_folder={len(system)}, apple_menu={len(apple_menu)}"
        )
    evidence = {
        "ordinal": ordinal,
        "mount": mounted.stdout.strip(),
        "systemFolder": system,
        "appleMenuItems": len(apple_menu),
    }
    (artifacts / f"{label}-disk.json").write_text(json.dumps(evidence, indent=2) + "\n")
    return evidence


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--package-binary", type=Path, default=PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=EMULATOR)
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--inspect-initial", action="store_true",
                        help="capture and print the first installer dialog, then shut down")
    parser.add_argument("--inspect-after-init", action="store_true",
                        help="initialize the target, inspect Finder, then shut down")
    parser.add_argument("--inspect-installer", action="store_true",
                        help="launch Install Mac OS, inspect its first screen, then shut down")
    args = parser.parse_args(argv)
    # This journey reconnects VNC across separate emulator processes. Keep vncdotool's one-shot
    # reactor alive between those connections; the module entry point tears it down in `finally`.

    work = args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-install-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    library = work / "VMs"
    artifacts = work / "artifacts"
    dump_dir = work / "ui"
    artifacts.mkdir(exist_ok=True)
    iso = args.iso.resolve() if args.iso else resolve_asset("iso-922")
    source_sha_before = sha256_file(iso)
    request = work / "create.json"
    create_request(request, iso)

    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    if session.resolve_console_transport() != "vnc":
        adapter.console_owner_pid = os.getpid()
    created = adapter.create(request)
    profile = created["profile"]
    vm_id = str(profile["id"])
    # Pin install acceptance off so SheepSSL default-on stays scoped (#3757).
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")

    proc = adapter.launch(vm_id, launch_overlays(dump_dir))
    ACTIVE_LAUNCHES.append((proc, vm_home))
    reader = run_newworld.OutputReader(proc)
    boot_log = wait_for_packaged_boot_log(vm_home, proc)
    if boot_log is None:
        raise siliconsheep.AcceptanceError("packaged launch did not publish a slot boot log")
    boot_text, sysv_mono = run_newworld.wait_for_text(
        boot_log, "[SYSV] osVersion=0x0922", 120.0, proc,
    )
    if sysv_mono is None:
        raise siliconsheep.AcceptanceError("fresh installer did not reach 9.2.2")

    legacy_port: int | None = None
    if session.resolve_console_transport() == "vnc":
        port_text = next(
            (line.split(None, 1)[1] for line in (vm_home / "prefs").read_text().splitlines()
             if line.startswith("vncport ")), "0",
        )
        legacy_port = int(port_text)
        if not run_newworld.wait_for_socket(legacy_port, timeout=20.0):
            raise siliconsheep.AcceptanceError("packaged VM did not expose its declared VNC port")
    vnc = session.open_console_for_log(boot_log, legacy_port=legacy_port)
    try:
        snap, dialog = wait_for_initial_dialog(dump_dir, proc)
        (artifacts / "initial-ui.txt").write_text(snap.render() + "\n")
        (artifacts / "initial-ui.json").write_text(json.dumps(snap.raw, indent=2) + "\n")
        vnc.capture(str(artifacts / "initial.png"))
        print(snap.render(), flush=True)
        print("front dialog items:", [(item.type, item.text) for item in dialog.items], flush=True)
        if args.inspect_initial:
            stop_authentically(vm_home, proc)
            print(f"PASS: packaged create/launch reached the fresh-target dialog; artifacts={artifacts}")
            return 0

        # The default name is sufficient and avoids depending on text-field focus; the durable
        # discriminator is the installed System tree, not a mutable volume label.
        held_click_dialog_item(vnc, snap, dialog, text="Initialize")
        confirm_initialize(vnc, dump_dir, proc)
        finder = wait_for_no_dialog(dump_dir, proc)
        (artifacts / "post-init-ui.txt").write_text(finder.render() + "\n")
        (artifacts / "post-init-ui.json").write_text(json.dumps(finder.raw, indent=2) + "\n")
        vnc.capture(str(artifacts / "post-init.png"))
        print(finder.render(), flush=True)

        if args.inspect_after_init:
            stop_authentically(vm_home, proc)
            print(f"PASS: packaged flow initialized the fresh target; artifacts={artifacts}")
            return 0

        # Finder's type-to-select/Open command is intermittently ignored while it is still
        # integrating the newly initialized volume. Prove the initialized disk persists across a
        # normal SheepStation stop/start, then begin installation from the settled Finder state.
        vnc.close(shutdown_reactor=False)
        vnc = None
        stop_authentically(vm_home, proc)
        initialized_boot = boot_log
        proc = adapter.launch(vm_id, launch_overlays(dump_dir, failure_evidence=artifacts))
        ACTIVE_LAUNCHES.append((proc, vm_home))
        run_newworld.OutputReader(proc)
        boot_log = wait_for_new_packaged_boot_log(vm_home, initialized_boot, proc)
        if boot_log is None:
            raise siliconsheep.AcceptanceError(
                "post-initialization relaunch did not publish a new boot log"
            )
        relaunch_text, ready = run_newworld.wait_for_text(
            boot_log, "[READY] desktop settled", 150.0, proc,
        )
        if ready is None or "[SYSV] osVersion=0x0922" not in relaunch_text:
            raise siliconsheep.AcceptanceError(
                "post-initialization relaunch did not return to the 9.2.2 installer Finder"
            )
        vnc = session.open_console_for_log(boot_log, legacy_port=legacy_port)
        volume = uidump.snapshot(dump_dir, timeout=10.0)
        if not volume.find(title="Mac OS 9.2.2"):
            volume = finder_open_and_wait(vnc, dump_dir, proc, "Mac OS 9.2.2")
        (artifacts / "installer-volume-ui.txt").write_text(volume.render() + "\n")
        installer = finder_open_and_wait(
            vnc, dump_dir, proc, "Mac OS Install",
            window_title="Install Macintosh Software",
        )
        (artifacts / "installer-ui.txt").write_text(installer.render() + "\n")
        (artifacts / "installer-ui.json").write_text(json.dumps(installer.raw, indent=2) + "\n")
        vnc.capture(str(artifacts / "installer.png"))
        print(installer.render(), flush=True)
        front = installer.front_window()
        if front is not None:
            print("installer items:", [(item.type, item.text) for item in front.items], flush=True)

        if args.inspect_installer:
            stop_authentically(vm_home, proc)
            retire_installer_exit_image(artifacts, boot_log)
            print(f"PASS: packaged flow launched the installer; artifacts={artifacts}")
            return 0

        copy_deadline: dict[str, float] = {}
        try:
            drive_installer(vnc, dump_dir, proc, artifacts,
                            deadline_observer=lambda _s, d: copy_deadline.update(deadline=d))
        except siliconsheep.AcceptanceError as exc:
            if str(exc) != COPY_DEADLINE_ERROR:
                raise
            verdict = classify_copy_failure(vm_home, proc, boot_log, artifacts,
                                            copy_deadline.get("deadline"))
            raise siliconsheep.AcceptanceError(
                f"{exc}{install_stall.fail_suffix(verdict)}") from exc
        stop_authentically(vm_home, proc)
        # #3245 review: judge the installer boot now, while its slot rundir (boot.log, launch)
        # is fresh; it fails the journey only at the final PASS point below.
        patch_receipt = installer_patch_receipt(boot_log, "completed")
        (artifacts / "installer-patch-receipt.json").write_text(
            json.dumps(patch_receipt, indent=2) + "\n")
        (artifacts / "installer-exit-ram-image.json").write_text(
            json.dumps(retire_installer_exit_image(artifacts, boot_log), indent=2) + "\n"
        )
    finally:
        if vnc is not None:
            vnc.close(shutdown_reactor=False)

    combined = Path(profile["disk_paths"][0])
    before = inspect_installed_target(
        combined, 2, work / "hfsutils-before", artifacts, "before-mark-installed",
    )
    marked = adapter.mark_installed(vm_id)
    marked_profile = marked["profile"]
    if not (
        profile["installer_partition"] == 6
        and profile["installed_partition"] == 7
        and marked_profile["installer_partition"] == 7
        and marked_profile["installed_partition"] == 6
        and marked_profile["active_boot_partition"] == 6
    ):
        raise siliconsheep.AcceptanceError("Mark as Installed did not perform the p6/p7 contract")
    after = inspect_installed_target(
        combined, 1, work / "hfsutils-after", artifacts, "after-mark-installed",
    )

    target_dump = work / "target-ui"
    target_proc = adapter.launch(vm_id, launch_overlays(target_dump))
    ACTIVE_LAUNCHES.append((target_proc, vm_home))
    target_reader = run_newworld.OutputReader(target_proc)
    target_boot = wait_for_new_packaged_boot_log(vm_home, boot_log, target_proc)
    if target_boot is None:
        raise siliconsheep.AcceptanceError("installed-target launch did not publish a boot log")
    target_text, ready = run_newworld.wait_for_text(
        target_boot, "[READY] desktop settled", 150.0, target_proc,
    )
    if ready is None or "[SYSV] osVersion=0x0922" not in target_text:
        raise siliconsheep.AcceptanceError("installed target did not reach 9.2.2 Finder/READY")

    target_vnc = session.open_console_for_log(target_boot, legacy_port=legacy_port)
    try:
        quit_first_boot_assistant(target_vnc, target_dump, target_proc, target_boot)
        # The installed target can open fixed-disk partition windows at Finder startup. Capture
        # the empty-drive baseline only after closing all document windows, because the mounted
        # eject frame below is deliberately a bare desktop; comparing unlike window states would
        # make a genuine guest eject look like zero restoration.
        for _ in range(8):
            baseline_snap = uidump.snapshot(target_dump, timeout=3.0)
            if not _open_document_windows(baseline_snap):
                break
            target_vnc.key("super-alt-w")
            time.sleep(0.8)
        else:
            raise siliconsheep.AcceptanceError(
                "Finder kept document windows open before the empty optical baseline"
            )
        target_vnc.click_when_converged(450, 450)
        target_vnc.move(450, 450, settle=0.4)
        empty_optical_desktop = artifacts / "combined-runtime-empty.png"
        target_vnc.capture(str(empty_optical_desktop))
        # #1065 acceptance stays on the existing production RPC. The guest must first mount
        # the inserted disc and then own the unmount; clearing retained host state alone would
        # forge success while Finder still had a live volume.
        inserted = adapter.insert_optical(vm_id, iso)
        if inserted["profile"].get("runtime_optical_media") != str(iso):
            raise siliconsheep.AcceptanceError(
                "combined-disk insert RPC did not retain the selected medium"
            )
        _, inserted_at = run_newworld.wait_for_text(
            target_boot, "[ATAPI-MEDIA] inserted", 20.0, target_proc,
        )
        if inserted_at is None:
            raise siliconsheep.AcceptanceError(
                "combined-disk device 1 did not acknowledge optical insertion"
            )
        try:
            mounted = finder_open_and_wait(
                target_vnc, target_dump, target_proc, "Mac OS Install",
                window_title="Install Macintosh Software",
            )
        except siliconsheep.AcceptanceError as first_open_error:
            # Setup Assistant is a delayed Startup Item and can retake the menu bar after the
            # first three Finder confirmations. If it did, converge through its authentic quit
            # flow again; do not turn an application-ownership race into an optical failure.
            retry = uidump.snapshot(target_dump, timeout=5.0)
            if not retry.find(title="Mac OS Setup Assistant"):
                raise first_open_error
            quit_first_boot_assistant(
                target_vnc, target_dump, target_proc, target_boot,
                appearance_timeout=3.0,
            )
            mounted = finder_open_and_wait(
                target_vnc, target_dump, target_proc, "Mac OS Install",
                window_title="Install Macintosh Software",
            )
        (artifacts / "combined-runtime-insert-ui.txt").write_text(mounted.render() + "\n")
        target_vnc.capture(str(artifacts / "combined-runtime-insert.png"))
        target_vnc.key("super-q")
        wait_for_window_absent(target_dump, target_proc, "Install Macintosh Software")
        # Select the runtime OPTICAL disc so Special > Eject targets it. Finder icons are not
        # introspectable and this desktop has a same-named fixed-disk volume, so the live enabled
        # Eject item is the discriminator; selecting the disc icon, not a window, is required.
        mounted_optical_desktop = artifacts / "combined-runtime-mounted.png"
        eject_item, optical_name = select_optical_for_eject(
            target_vnc, target_dump, target_proc, mounted_optical_desktop,
        )
        if eject_item is None or not eject_item.enabled:
            raise siliconsheep.AcceptanceError(
                "Finder did not enable Eject for combined-disk runtime optical media"
                + (f" (optical volume {optical_name!r})" if optical_name else "")
            )
        pre_eject_text = target_boot.read_text(errors="replace")
        pre_eject_log_offset = len(pre_eject_text)
        rpc_endpoint = rpc.socket_path_from_log(pre_eject_text)
        with rpc.RpcClient.connect(rpc_endpoint) as stats_client:
            stats_before = phase_profile.parse_stats(
                stats_client.invoke_get_string(rpc.METHOD_GET_STATS)
            )
        guest_ejects_before = int(stats_before.get("guest_ejects", "0"))
        # Fire the guest eject and CONVERGE. Guest input is lossy on the NewWorld path, so a single
        # Command-E can be dropped; the disc ICON stays selected until it ejects, so re-deliver
        # Special > Eject (Command-E) until the guest actually ejects (marker + counter) or the
        # deadline. Only then measure the desktop restoration -- that assertion raises on failure,
        # so it must not gate a merely-dropped keystroke.
        guest_ejects_after = guest_ejects_before
        guest_eject_log = pre_eject_text
        fired = 0
        deadline = time.monotonic() + 60.0
        while time.monotonic() < deadline and target_proc.poll() is None:
            target_vnc.key("super-e")
            fired += 1
            time.sleep(2.0)
            guest_eject_log = target_boot.read_text(errors="replace")
            with rpc.RpcClient.connect(rpc_endpoint) as stats_client:
                stats_after = phase_profile.parse_stats(
                    stats_client.invoke_get_string(rpc.METHOD_GET_STATS)
                )
            guest_ejects_after = int(stats_after.get("guest_ejects", "0"))
            if ("[ATAPI-MEDIA] guest-ejected" in guest_eject_log[pre_eject_log_offset:]
                    and guest_ejects_after > guest_ejects_before):
                break
        print(f"[eject-fire] attempts={fired} guest_ejects "
              f"{guest_ejects_before}->{guest_ejects_after}", flush=True)
        # This assertion deliberately precedes eject_optical(): the host RPC can reconcile
        # retained state, but must never manufacture the marker accepted as guest ownership.
        require_new_guest_eject(
            guest_eject_log, pre_eject_log_offset,
            guest_ejects_before, guest_ejects_after,
        )
        guest_restoration = wait_for_guest_desktop_restoration(
            target_vnc, artifacts / "combined-runtime-ejected.png",
            empty_optical_desktop, mounted_optical_desktop, target_proc,
            box=COMBINED_OPTICAL_ICON_BOX,
        )
        ejected = adapter.eject_optical(vm_id)
        if ejected["profile"].get("runtime_optical_media") is not None:
            raise siliconsheep.AcceptanceError(
                "combined-disk eject RPC did not clear retained media"
            )
        (artifacts / "combined-runtime-eject.json").write_text(json.dumps({
            "preCommandELogOffset": pre_eject_log_offset,
            "guestEjectsBefore": guest_ejects_before,
            "guestEjectsAfter": guest_ejects_after,
            "guestDesktopRestoration": guest_restoration,
            "hostReconciliationAfterGuestProof": True,
        }, indent=2) + "\n")
    finally:
        target_vnc.close(shutdown_reactor=False)
    emu_pid = managed_emulator_pid(vm_home)
    os.kill(emu_pid, signal.SIGHUP)
    await_restart(vm_home, target_proc, target_reader, emu_pid, 1, "first")

    relaunched_boot = wait_for_new_packaged_boot_log(
        vm_home, target_boot, target_proc, expected_generation=2,
    )
    if relaunched_boot is None:
        raise siliconsheep.AcceptanceError("Restart did not publish a new authoritative boot log")
    relaunched_text, ready2 = run_newworld.wait_for_text(
        relaunched_boot, "[READY] desktop settled", 150.0, target_proc,
        expected_count=2,
    )
    if ready2 is None or "[SYSV] osVersion=0x0922" not in post_restart_slice(relaunched_text):
        raise siliconsheep.AcceptanceError("post-Restart target did not reach 9.2.2 Finder/READY")
    # Setup Assistant is a first-boot-only application and was already dismissed on the target's
    # initial launch. READY plus the 9.2.2 system version is the relaunch contract; requiring the
    # assistant to reappear would reject the authentic persistent lifecycle we are proving.

    # Prove the supported lifecycle is repeatable, not merely a one-shot recovery
    # from the freshly installed target's first boot. The same supervisor and emulator
    # process stay alive while a second authentic guest RESET resets in place and
    # reaches Finder again.
    second_emu_pid = managed_emulator_pid(vm_home)
    os.kill(second_emu_pid, signal.SIGHUP)
    await_restart(vm_home, target_proc, target_reader, second_emu_pid, 2, "second")

    second_relaunch_boot = wait_for_new_packaged_boot_log(
        vm_home, relaunched_boot, target_proc, expected_generation=3,
    )
    if second_relaunch_boot is None:
        raise siliconsheep.AcceptanceError(
            "second Restart did not publish a new authoritative boot log"
        )
    second_relaunch_text, ready3 = run_newworld.wait_for_text(
        second_relaunch_boot, "[READY] desktop settled", 150.0, target_proc,
        expected_count=3,
    )
    if ready3 is None or "[SYSV] osVersion=0x0922" not in post_restart_slice(second_relaunch_text):
        raise siliconsheep.AcceptanceError(
            "second post-Restart target did not reach 9.2.2 Finder/READY"
        )
    stop_authentically(vm_home, target_proc)

    first_final = target_boot.read_text(errors="replace")
    second_final = relaunched_boot.read_text(errors="replace")
    third_final = second_relaunch_boot.read_text(errors="replace")
    if reset_ack_count(first_final) < 1:
        raise siliconsheep.AcceptanceError("first target boot lacks authentic RESET acknowledgement")
    if reset_ack_count(second_final) < 2:
        raise siliconsheep.AcceptanceError("first relaunch lacks authentic RESET acknowledgement")
    if powerdown_ack_count(third_final) < 1:
        raise siliconsheep.AcceptanceError("second relaunch lacks authentic POWERDOWN acknowledgement")
    # DUMP-DONE is specifically gated by NS_TERM_DUMP: it authenticates a diagnostic
    # timeout's atexit drain, not a normal packaged lifecycle. These three runs instead
    # require the guest-produced Cuda acknowledgement above and the supervisor's exact
    # restart/stop exit contracts in await_restart()/stop_authentically(). Requiring the
    # timeout-only sentinel here would reject genuine guest Restart and Power Down.
    source_sha_after = sha256_file(iso)
    if source_sha_after != source_sha_before:
        raise siliconsheep.AcceptanceError("source installer changed during packaged lifecycle")

    result = {
        "verdict": "PASS",
        "reason": "packaged combined install/runtime-optical/two-restart/shutdown lifecycle passed",
        "packageBinary": str(adapter.binary),
        "isolatedLibrary": str(library),
        "vmId": vm_id,
        "source": {"path": str(iso), "sha256": source_sha_after, "unchanged": True},
        "disk": {"path": str(combined), "before": before, "after": after},
        "markedProfile": marked_profile,
        "runs": {
            "initialization": str(initialized_boot),
            "installer": str(boot_log),
            "target": str(target_boot),
            "relaunch": str(relaunched_boot),
            "second_relaunch": str(second_relaunch_boot),
        },
        "bootLogReceipts": {
            stage: fast_path.receipts(
                log_path.read_text(errors="replace") if log_path.exists() else "",
                runner=f"siliconsheep-install ({stage})")
            for stage, log_path in (
                ("initialization", initialized_boot),
                ("installer", boot_log),
                ("target", target_boot),
                ("relaunch", relaunched_boot),
                ("second_relaunch", second_relaunch_boot),
            )
        },
        "guiBoundary": "packaged backend CLI; Tauri WebView clicks not exercised",
        "installerPatchReceipt": patch_receipt,
    }
    patch_failure = installer_patch_failure(patch_receipt)
    if patch_failure is not None:
        result["verdict"] = "FAIL"
        result["reason"] = patch_failure
        (artifacts / "lifecycle.json").write_text(json.dumps(result, indent=2) + "\n")
        raise siliconsheep.AcceptanceError(patch_failure)
    (artifacts / "lifecycle.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"PASS: {result['reason']}", flush=True)
    print(f"evidence: {artifacts / 'lifecycle.json'}", flush=True)
    return 0


if __name__ == "__main__":
    exit_code = 0
    try:
        exit_code = main()
    except siliconsheep.AcceptanceError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        exit_code = 3
    finally:
        cleanup_active_launches()
        vnc_driver.shutdown()
    raise SystemExit(exit_code)
