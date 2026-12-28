#!/usr/bin/env python3
"""Observe Mac OS 9.2.2 Virtual Memory on a fresh packaged VM clone (#1148).

This first lane is deliberately read-only in the guest.  It records the File Mapping Gestalt
terminal and, when Finder can safely reach it by name, the raw Memory control-panel UIDUMP and
pixels.  It never clicks a control or infers a toggle from an opaque custom pane.

KNOWN LIMITATION (#1198, since NS_M18_GUEST_VM_OFF defaulted on for NewWorld): this emulator
does not implement the classic VM engine's real page-fault/backing-store machinery, so letting
StartVM actually run crashes any guest whose saved System has VM turned on (see #1198). The
default fix stubs StartVM instead of letting it run for real. Consequence for THIS script:
qualify_product_restart_transition()'s PASS branch (real "fileMappingOn=True,
capabilityReady=True" after a guest-initiated restart with VM pending-on) is now structurally
unreachable under any NS_M18_GUEST_VM_OFF setting -- leaving it at its default (on) means
StartVM never runs, so $B78/VMGlobals can never go non-zero; overriding it to 0 lets StartVM
run for real, which is exactly the configuration #1198 shows crashes with error 226 on a
VM-on System. Every real invocation of this qualifier against a live boot will therefore land
in the "pending-on-preserved-but-post-restart-capability-inactive" INCONCLUSIVE branch, not
PASS, until real VM backing-store support exists. This is not a bug in the parsing logic here
-- it correctly reports what the boot logs say -- it's an honest ceiling on what this lane can
currently observe. Do not read a run of INCONCLUSIVEs from this script as a new regression.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path
from types import SimpleNamespace

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (bootvol, fast_path, finder, hilite, launch_custody, modal_alert, native_nvram, newworld, observe,
                   session, shutdown_wait, siliconsheep, uidump)
from sse2e.vnc import Vnc
from sse2e import vnc as vnc_driver

import run_newworld
import run_newworld_restart
import run_siliconsheep_import as imported
import run_siliconsheep_install as installer
import run_siliconsheep_optical as optical


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
BOOT_LOCK = SHEEPSHAVER / "tools" / "ns-boot-lock.sh"
SCREEN_VERDICT = SHEEPSHAVER / "tools" / "ss-screen-verdict.py"
HFS_DISK_RECEIPT = SHEEPSHAVER / "tools" / "diagnostics" / "ns_hfs_disk_receipt.py"
COHERENT_VMON_PROFILE = "newworld-native-product-v0228"
COHERENT_VMON_ENV: dict[str, str] = {
    "NS_M18_GUEST_VM_OFF": "0",
}
_TOOL_MODULES: dict[str, object] = {}


ATI_ZERO_KEYS = (
    "NS_M18_DEV_ATI",
    "NS_M18_ATI_APERTURES",
    "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D",
    "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
    "NS_M18_RAGE128PS_FINDER_HOSTDATA",
)
NVRAM_NAME = ".sheepshaver_nvram"
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"
GESTALT_RE = re.compile(
    r"^\[FILE-MAPPING-GESTALT\] generation=(?P<generation>\d+) "
    r"samples=(?P<samples>\d+) "
    r"flmp_err_raw=(?P<flmp_err_raw>[0-9a-fA-F]{4}) "
    r"flmp_oserr=(?P<flmp_oserr>-?\d+) flmp_attrs=(?P<flmp_attrs>[0-9a-fA-F]{8}) "
    r"api_present=(?P<api_present>[01]) multiple_files_fix=(?P<multiple_files_fix>[01]) "
    r"vm_err_raw=(?P<vm_err_raw>[0-9a-fA-F]{4}) "
    r"vm_oserr=(?P<vm_oserr>-?\d+) vm_attrs=(?P<vm_attrs>[0-9a-fA-F]{8}) "
    r"vm_present=(?P<vm_present>[01]) file_mapping_on=(?P<file_mapping_on>[01]) "
    r"stable=(?P<stable>[01]) integrity=(?P<integrity>PASS|INCONCLUSIVE)$",
    re.MULTILINE,
)


def launch_overlays(ui: Path) -> dict[str, str]:
    """Return the entire experiment overlay; explicit zeroes prevent default ATI leakage."""
    return {
        "NS_INPUT_LOCKOUT": "1",
        "NS_UI_DUMP_DIR": str(ui),
        "NS_FILE_MAPPING_GESTALT_OBSERVER": "1",
        "NS_SHEEPSSL": "0",
        **{key: "0" for key in ATI_ZERO_KEYS},
    }


PREF_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def parse_env_overlays(values: list[str]) -> dict[str, str]:
    """Parse explicit diagnostic overlays without silently inventing a gate."""
    overlays: dict[str, str] = {}
    for value in values:
        key, separator, setting = value.partition("=")
        if not separator or not key or not setting or key in overlays:
            raise argparse.ArgumentTypeError(
                f"--env must be a unique non-empty KEY=VALUE (got {value!r})")
        overlays[key] = setting
    return overlays


def parse_pref_overlays(values: list[str]) -> dict[str, str]:
    """Parse repeatable SheepShaver preference overrides (--pref NAME=VALUE)."""
    overlays: dict[str, str] = {}
    for value in values:
        key, separator, setting = value.partition("=")
        if (
            not separator
            or not PREF_NAME_RE.fullmatch(key)
            or not setting
            or any(char.isspace() for char in setting)
            or key in overlays
        ):
            raise argparse.ArgumentTypeError(
                f"--pref must be a unique NAME=VALUE without whitespace (got {value!r})")
        overlays[key] = setting
    return overlays


def parse_file_mapping_terminal(text: str, *, expected_generation: int = 0) -> dict[str, object]:
    """Parse exactly one terminal row and qualify only a complete, stable observation."""
    matches = list(GESTALT_RE.finditer(text))
    if len(matches) != 1:
        return {
            "status": "INCONCLUSIVE",
            "reason": f"expected exactly one terminal row, found {len(matches)}",
            "fileMappingOn": None,
        }
    raw = matches[0].groupdict()
    decimal = {"generation", "samples", "flmp_oserr", "api_present",
               "multiple_files_fix", "vm_oserr", "vm_present", "file_mapping_on", "stable"}
    hexadecimal = {"flmp_err_raw", "flmp_attrs", "vm_err_raw", "vm_attrs"}
    values = {
        key: (int(value) if key in decimal else int(value, 16) if key in hexadecimal else value)
        for key, value in raw.items()
    }
    flmp_signed = (values["flmp_err_raw"] - 0x10000
                   if values["flmp_err_raw"] & 0x8000 else values["flmp_err_raw"])
    vm_signed = (values["vm_err_raw"] - 0x10000
                 if values["vm_err_raw"] & 0x8000 else values["vm_err_raw"])
    fields_consistent = (
        values["flmp_oserr"] == flmp_signed
        and values["vm_oserr"] == vm_signed
        and values["api_present"] == int(
            values["flmp_err_raw"] == 0 and bool(values["flmp_attrs"] & 1))
        and values["multiple_files_fix"] == int(
            values["flmp_err_raw"] == 0 and bool(values["flmp_attrs"] & 2))
        and values["vm_present"] == int(
            values["vm_err_raw"] == 0 and bool(values["vm_attrs"] & 1))
        and values["file_mapping_on"] == int(
            values["vm_err_raw"] == 0 and bool(values["vm_attrs"] & 8))
    )
    qualified = (
        values["generation"] == expected_generation
        and values["samples"] == 2
        and values["stable"] == 1
        and values["integrity"] == "PASS"
        and fields_consistent
    )
    return {
        "status": "PASS" if qualified else "INCONCLUSIVE",
        "reason": "complete-stable-two-sample-terminal" if qualified
                  else "terminal-liveness-or-integrity-failed",
        "apiPresent": (bool(values["api_present"])
                       if qualified and values["flmp_err_raw"] == 0 else None),
        "fileMappingOn": (bool(values["file_mapping_on"])
                          if qualified and values["vm_err_raw"] == 0 else None),
        "capabilityReady": bool(
            qualified and values["flmp_err_raw"] == 0 and values["api_present"]
            and values["vm_err_raw"] == 0 and values["vm_present"]
            and values["file_mapping_on"]
        ),
        "fields": values,
        "line": matches[0].group(0),
    }


def qualify_product_restart_transition(
    before_text: str,
    after_text: str,
    supervisor_text: str,
    *,
    vm_id: str,
    same_boot_log: bool,
    pending_on_authenticated: bool,
    identity_unchanged_across_restart: bool = True,
    extfs_isolated_across_restart: bool = True,
    post_restart_shutdown_authenticated: bool = True,
) -> dict[str, object]:
    """Join VM Off -> authenticated pending On -> same-PID Restart -> VM On.

    SheepStation's product Restart resets the emulator in-process (same PID, #3360).
    Consequently generation 0 (before reset) and generation 1 (after reset) share one
    boot.log and carry observer generations 0 and 1 respectively. The supervisor restart
    event and same boot-log identity are mandatory parts of the join.
    """
    before = parse_file_mapping_terminal(before_text, expected_generation=0)
    after = parse_file_mapping_terminal(after_text, expected_generation=1)
    events = siliconsheep.parse_events(supervisor_text)
    restarted = [
        event for event in events
        if event.get("event") in ("restarted", "vm-samepid-restarted")
    ]
    authentic_guest_reset = "[CUDA] authentic guest RESET acknowledged" in before_text
    restart_identity_ok = (
        len(restarted) == 1 and restarted[0].get("id") == vm_id
    )
    journey_passed = (
        before["status"] == "PASS"
        and before["fileMappingOn"] is False
        and pending_on_authenticated
        and authentic_guest_reset
        and restart_identity_ok
        and same_boot_log
        and identity_unchanged_across_restart
        and extfs_isolated_across_restart
        and after["status"] == "PASS"
        and after["fileMappingOn"] is True
        and after["capabilityReady"] is True
    )
    valid = journey_passed and post_restart_shutdown_authenticated
    if valid:
        reason = "off-pending-on-authentic-product-restart"
    elif journey_passed:
        reason = "post-restart-shutdown-unconfirmed"
    elif (before["status"] == "PASS" and after["status"] == "PASS"
          and pending_on_authenticated and authentic_guest_reset
          and restart_identity_ok and same_boot_log
          and identity_unchanged_across_restart and extfs_isolated_across_restart
          and after["fileMappingOn"] is False):
        reason = "pending-on-preserved-but-post-restart-capability-inactive"
    else:
        reason = "restart-lifecycle-or-capability-join-failed"
    return {
        "status": "PASS" if valid else "INCONCLUSIVE",
        "journeyPassed": journey_passed,
        "reason": reason,
        "before": before,
        "after": after,
        "pendingOnAuthenticated": pending_on_authenticated,
        "authenticGuestReset": authentic_guest_reset,
        "sameBootLog": same_boot_log,
        "identityUnchangedAcrossRestart": identity_unchanged_across_restart,
        "extfsIsolatedAcrossRestart": extfs_isolated_across_restart,
        "postRestartShutdownAuthenticated": post_restart_shutdown_authenticated,
        "restartEvents": restarted,
        "restartIdentityOk": restart_identity_ok,
    }


def memory_on_off_state(snap: uidump.Snapshot) -> dict[str, object]:
    """Read the exact live-title VM radio pair from the exact active Memory dialog.

    The DITL's stored bytes are not enough: control titles and values are mutable guest state.
    Requiring one live ``On`` and one live ``Off`` control prevents a nearby radio group or a
    stale resource label from being promoted into a VM request.  This helper is observation-only;
    it deliberately returns no click point.
    """
    front = snap.front_window()
    if not (
        snap.raw.get("sysVersion") == "9.2.2"
        and front is not None and front.title == "Memory"
        and front.is_dialog and front.active and front.visible and not front.suspect
    ):
        raise AssertionError("expected the exact active Mac OS 9.2.2 Memory dialog")
    def exact_item(index: int, item_type: str, text: str,
                   bounds: tuple[int, int, int, int]) -> uidump.Item:
        matches = [item for item in front.items if item.index == index]
        if len(matches) != 1:
            raise AssertionError(f"Memory item {index} is absent or duplicated")
        item = matches[0]
        actual = (item.rect.left, item.rect.top, item.rect.right, item.rect.bottom)
        if item.type != item_type or item.text != text or actual != bounds:
            raise AssertionError(
                f"Memory item {index} did not match {item_type} {text!r} at {bounds}: "
                f"type={item.type!r} text={item.text!r} bounds={actual}"
            )
        return item

    # Exact 9.2.2 Memory DITL 130 (SHA-256 c3dce413...): item 2 names
    # this section, while resource controls 141/142 are items 4/5. Memory has
    # three legitimate On/Off pairs, so global title matching would select the
    # RAM Disk or offscreen Startup Memory Tests group by accident.
    exact_item(2, "staticText", "Virtual Memory", (144, 170, 249, 182))
    on = exact_item(4, "control", "On", (144, 190, 181, 202))
    off = exact_item(5, "control", "Off", (144, 204, 181, 216))
    if on.crect is None or off.crect is None or (
        (on.crect.left, on.crect.top, on.crect.right, on.crect.bottom)
            != (144, 190, 181, 202)
        or (off.crect.left, off.crect.top, off.crect.right, off.crect.bottom)
            != (144, 204, 181, 216)
    ):
        raise AssertionError("Memory Virtual Memory control rects did not self-authenticate")
    if on.value not in (0, 1) or off.value not in (0, 1):
        raise AssertionError(f"Memory On/Off values are not Boolean: {on.value!r}/{off.value!r}")
    return {
        "dialogTitle": front.title,
        "dialogPtr": window_ptr(snap, front),
        "nonce": snap.raw.get("nonce"),
        "ticks": snap.raw.get("ticks"),
        "on": {"index": on.index, "value": on.value, "enabled": on.enabled},
        "off": {"index": off.index, "value": off.value, "enabled": off.enabled},
        "requestedOn": on.value == 1 and off.value == 0,
        "paneClicked": False,
    }


def require_pending_on_receipt(snap: uidump.Snapshot) -> dict[str, object]:
    """Require the already-present pending-On UI state without manufacturing it."""
    state = memory_on_off_state(snap)
    if not state["requestedOn"]:
        raise AssertionError(
            "Memory did not expose the required pending On=1 / Off=0 state; no pane click made"
        )
    return state


def validate_managed_clone(profile: dict, vm_home: Path, source: Path,
                           source_sha256: str) -> dict[str, object]:
    """Fail closed unless SheepStation made one private, optical-free managed system disk."""
    home = vm_home.resolve()
    paths = profile.get("disk_paths")
    managed = Path(profile.get("system_disk", "")).resolve()
    provenance = profile.get("system_disk_import") or {}
    if not (
        profile.get("storage_topology") == "native-separate-v1"
        and profile.get("installer_media") is None
        and isinstance(paths, list) and paths == [str(managed)]
        and managed.parent == home
        and managed != source.resolve()
        and provenance.get("source_path") == str(source.resolve())
        and provenance.get("source_sha256") == source_sha256
    ):
        raise siliconsheep.AcceptanceError(
            "packaged VM is not one private optical-free managed clone"
        )
    return {
        "vmHome": str(home),
        "systemDisk": str(managed),
        "nvram": str(home / NVRAM_NAME),
        "diskDevice": managed.stat().st_dev,
        "diskInode": managed.stat().st_ino,
        "source": str(source.resolve()),
        "sourceSha256": source_sha256,
    }


def require_no_optical_prefs(prefs: Path) -> None:
    lines = [line.strip() for line in prefs.read_text(errors="replace").splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    if "nocdrom true" not in lines or any(line.startswith("cdrom ") for line in lines):
        raise siliconsheep.AcceptanceError(
            "packaged VM prefs do not prove one empty optical configuration"
        )


def require_extfs_disabled(prefs: Path) -> None:
    lines = [line.strip() for line in prefs.read_text(errors="replace").splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    extfs = [line for line in lines if line.startswith("extfs ")]
    # The Unix platform default is extfs=/ when the preference is absent.  An
    # omitted line therefore mounts an unrelated host filesystem and can make
    # Memory enumerate a DQE that has no Device Manager DCE.  Persist the product
    # API's explicit disconnect so this VM gate measures VM, not shared folders.
    if extfs != ["extfs false"]:
        raise siliconsheep.AcceptanceError(
            "packaged VM prefs do not prove ExtFS is explicitly disconnected"
        )


def extfs_isolated(log_text: str) -> bool:
    """Reject both the NewWorld installer seam and a completed ExtFS mount."""
    return "[EXTFS-NEWWORLD]" not in log_text and "[EXTFS] mounted" not in log_text


def identity_unchanged(before: dict[str, object]) -> bool:
    disk = Path(str(before["systemDisk"]))
    home = Path(str(before["vmHome"]))
    try:
        current = disk.lstat()
        return (
            disk.parent.resolve() == home
            and stat.S_ISREG(current.st_mode)
            and current.st_dev == before["diskDevice"]
            and current.st_ino == before["diskInode"]
            and str(home / NVRAM_NAME) == before["nvram"]
        )
    except OSError:
        return False


def finder_authenticated(snap: uidump.Snapshot) -> bool:
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    return (
        snap.raw.get("sysVersion") == "9.2.2"
        and not snap.modal_active
        and "Special" in menus
        and snap.front_window() is not None
    )


def boot_volume_name(system_disk: Path) -> str:
    """Read the mounted Finder name from the private clone's HFS catalog."""
    verdict = bootvol.classify_boot_volume(str(system_disk))
    if (not verdict.is_hfs or verdict.system_version != "9.2.2"
            or not verdict.volume_name or "\x00" in verdict.volume_name):
        raise siliconsheep.AcceptanceError(
            "managed disk did not expose one qualified Mac OS 9.2.2 HFS volume name"
        )
    return verdict.volume_name


def window_ptr(snap: uidump.Snapshot, window: uidump.Window) -> str | None:
    """Resolve a window's nonce-local identity from its raw record."""
    matches = [raw.get("ptr") for raw in snap.raw.get("windows", [])
               if raw.get("index") == window.index and isinstance(raw.get("ptr"), str)
               and raw.get("ptr")]
    return matches[0] if len(matches) == 1 else None


def finder_child_transition(before: uidump.Snapshot, after: uidump.Snapshot,
                            *, expected_title: str) -> bool:
    """Identify a fresh active, exactly named Finder child; its parent may remain visible."""
    parent = before.front_window()
    child = after.front_window()
    if parent is None or child is None:
        return False
    parent_ptr = window_ptr(before, parent)
    child_ptr = window_ptr(after, child)
    if parent_ptr is None or child_ptr is None:
        return False
    before_ptrs = {
        ptr for window in before.windows if (ptr := window_ptr(before, window)) is not None
    }
    parent_after = next(
        (window for window in after.windows if window_ptr(after, window) == parent_ptr), None)
    return (
        finder_authenticated(before) and finder_authenticated(after)
        and child_ptr != parent_ptr and child_ptr not in before_ptrs
        and child.title == expected_title and child.role != "desktop"
        and child.window_class == "document"
        and child.active and child.visible and not child.is_dialog and not child.suspect
        and (parent_after is None or not parent_after.active)
    )


def open_opaque_finder_child(vnc: Vnc, ui: Path, proc, name: str,
                             *, timeout: float = 25.0) -> uidump.Snapshot:
    """Open one named Finder child and authenticate its transition, not its bad title."""
    deadline = time.monotonic() + timeout
    before = None
    while time.monotonic() < deadline and proc.poll() is None:
        candidate = uidump.snapshot(ui, timeout=min(5.0, deadline - time.monotonic()))
        if finder_authenticated(candidate):
            before = candidate
            break
        time.sleep(0.3)
    if before is None:
        raise TimeoutError(f"Finder did not regain the parent before opening {name!r}")
    ptr = window_ptr(before, before.front_window())
    if not ptr or before.front_window().title != "System Folder":
        raise TimeoutError(f"unidentified System Folder before opening {name!r}")
    finder.dispatch_open(None, name, vnc=vnc, dump_dir=ui, parent_title="System Folder",
                         parent_ptr=ptr, alive=lambda: proc.poll() is None,
                         select_settle=uidump.FINDER_SELECT_SETTLE, timeout=deadline - time.monotonic())
    while time.monotonic() < deadline and proc.poll() is None:
        after = uidump.snapshot(ui, timeout=min(5.0, deadline - time.monotonic()))
        if finder_child_transition(before, after, expected_title=name):
            return after
        time.sleep(0.3)
    raise TimeoutError(f"opening Finder child {name!r} produced no authenticated transition")


def require_active_finder_parent(ui: Path, expected_title: str,
                                 *, rejected_path: Path | None = None) -> uidump.Snapshot:
    """Prove type-to-select will address the intended Finder parent, not a transient window."""
    snap = uidump.snapshot(ui, timeout=5.0)
    front = snap.front_window()
    title_ok = front is not None and (
        front.title == expected_title
        or (expected_title == "Desktop" and front.role == "desktop")
    )
    if not finder_authenticated(snap) or not title_ok or front is None or front.is_dialog:
        if rejected_path is not None:
            rejected_path.write_text(json.dumps(snap.raw, indent=2) + "\n")
        actual = front.title if front is not None else None
        raise TimeoutError(
            f"expected active Finder parent {expected_title!r}, found {actual!r}")
    return snap


def localization_finder_open_and_wait(vnc: Vnc, ui: Path, proc, name: str, *,
                                      parent_title: str, window_title: str,
                                      attempts: int = 60, artifacts: Path | None = None,
                                      rejection_label: str | None = None) -> uidump.Snapshot:
    """Retry a Finder open only after reauthenticating its active parent each time."""
    last_error: Exception | None = None
    for attempt in range(attempts):
        try:
            rejected = (artifacts / f"{rejection_label}-parent-rejected-{attempt}.uidump.json"
                        if artifacts is not None and rejection_label else None)
            if rejected is None:
                require_active_finder_parent(ui, parent_title)
            else:
                require_active_finder_parent(ui, parent_title, rejected_path=rejected)
            return uidump.finder_open_and_wait(
                vnc, ui, name, window_title=window_title, parent_title=parent_title,
                attempts=1, timeout=15.0, alive=lambda: proc.poll() is None,
            )
        except TimeoutError as exc:
            last_error = exc
            # Control Strip takes short authentic foreground turns after Finder
            # READY. Ten tightly spaced probes phase-locked entirely inside one
            # measured turn; a bounded 30-second reacquisition window waits for
            # the exact parent without ever typing through the background owner.
            time.sleep(0.5)
    raise TimeoutError(f"opening {name!r} from {parent_title!r} failed: {last_error}")


def memory_panel_transition(before: uidump.Snapshot, after: uidump.Snapshot) -> bool:
    """Require the named CDEV to replace Finder; an opaque folder is not the panel."""
    old = before.front_window()
    front = after.front_window()
    menus = {menu.title for menu in after.menu_bar.menus} if after.menu_bar else set()
    return (
        old is not None and front is not None
        and window_ptr(before, old) is not None and window_ptr(after, front) is not None
        and finder_authenticated(before)
        and after.raw.get("sysVersion") == "9.2.2" and not after.modal_active
        and window_ptr(after, front) != window_ptr(before, old)
        and front.visible and not front.suspect
        and front.role != "desktop" and "Memory" in front.title
        and "Special" not in menus
    )


def open_memory_panel(vnc: Vnc, ui: Path, proc,
                      *, timeout: float = 25.0) -> uidump.Snapshot:
    deadline = time.monotonic() + timeout
    before = uidump.snapshot(ui, timeout=min(timeout, 10.0))
    parent = before.front_window()
    ptr = window_ptr(before, parent) if parent else None
    if not finder_authenticated(before) or not ptr or parent.title != "Control Panels":
        raise TimeoutError("Finder did not own Control Panels before opening Memory")
    finder.dispatch_open(None, "Memory", vnc=vnc, dump_dir=ui, parent_title="Control Panels",
                         parent_ptr=ptr, alive=lambda: proc.poll() is None,
                         select_settle=uidump.FINDER_SELECT_SETTLE, timeout=deadline - time.monotonic())
    while time.monotonic() < deadline and proc.poll() is None:
        after = uidump.snapshot(ui, timeout=min(5.0, deadline - time.monotonic()))
        if memory_panel_transition(before, after):
            return after
        time.sleep(0.3)
    raise TimeoutError("Memory did not replace Finder with an authenticated control-panel window")


def observe_memory_panel(vnc: Vnc, ui: Path, artifacts: Path, proc,
                         volume_name: str) -> dict[str, object]:
    """Capture raw panel evidence when semantic Finder navigation succeeds; never click it."""
    try:
        initial = uidump.snapshot(ui, timeout=30.0)
        (artifacts / "finder-ready.uidump.json").write_text(
            json.dumps(initial.raw, indent=2) + "\n")
        if not finder_authenticated(initial):
            return {"status": "unreachable", "reason": "Finder UIDUMP not authenticated",
                    "toggleState": "UNKNOWN"}
        for name, parent in ((volume_name, None), ("System Folder", volume_name)):
            uidump.finder_open_and_wait(
                vnc, ui, name, window_title=name, parent_title=parent,
                alive=lambda: proc.poll() is None,
            )
        # A fresh but misnamed document is insufficient. Require Control Panels
        # before the separate Memory transition can be attempted.
        control_panels = open_opaque_finder_child(vnc, ui, proc, "Control Panels")
        (artifacts / "control-panels.uidump.json").write_text(
            json.dumps(control_panels.raw, indent=2) + "\n")
        snap = open_memory_panel(vnc, ui, proc)
        front = snap.front_window()
        if front is None or "Memory" not in front.title or not front.visible or front.suspect:
            return {"status": "unreachable", "reason": "Memory was not a proven front window",
                    "toggleState": "UNKNOWN"}
        raw_path = artifacts / "memory-panel.uidump.json"
        png_path = artifacts / "memory-panel.png"
        raw_path.write_text(json.dumps(snap.raw, indent=2) + "\n")
        (artifacts / "memory-panel.txt").write_text(snap.render() + "\n")
        vnc.capture(str(png_path))
        return {
            "status": "observed",
            "rawUidump": str(raw_path),
            "png": str(png_path),
            # UIDUMP may omit custom pane controls. This lane intentionally does not convert
            # pixels, labels, or a guessed coordinate into a VM-setting claim.
            "toggleState": "UNKNOWN",
            "claimBoundary": "raw panel only; no toggle coordinate used or state inferred",
        }
    except (TimeoutError, OSError, AssertionError) as exc:
        return {"status": "unreachable", "reason": str(exc), "toggleState": "UNKNOWN"}


def open_memory_from_finder(vnc: Vnc, ui: Path, artifacts: Path, proc,
                            volume_name: str, *, label: str) -> uidump.Snapshot:
    """Navigate the authenticated Finder hierarchy and return the exact Memory dialog."""
    for name, parent in ((volume_name, "Desktop"), ("System Folder", volume_name)):
        localization_finder_open_and_wait(
            vnc, ui, proc, name, parent_title=parent, window_title=name,
            artifacts=artifacts, rejection_label=f"{label}-{name.lower().replace(' ', '-')}")
    control_panels = open_opaque_finder_child(vnc, ui, proc, "Control Panels")
    (artifacts / f"{label}-control-panels.uidump.json").write_text(
        json.dumps(control_panels.raw, indent=2) + "\n")
    memory = open_memory_panel(vnc, ui, proc)
    (artifacts / f"{label}-memory.uidump.json").write_text(
        json.dumps(memory.raw, indent=2) + "\n")
    return memory


def close_memory_to_finder(vnc: Vnc, ui: Path, proc, *, timeout: float = 30.0) -> uidump.Snapshot:
    """Quit the authenticated CDEV and require fresh Finder ownership before Restart."""
    vnc.key("super-q")
    deadline = time.monotonic() + timeout
    last_error: Exception | None = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(ui, timeout=min(3.0, deadline - time.monotonic()))
            if finder_authenticated(snap):
                return snap
            last_error = AssertionError("fresh snapshot was not owned by Finder")
        except (TimeoutError, OSError, AssertionError) as exc:
            last_error = exc
        time.sleep(0.3)
    raise TimeoutError(f"Memory did not return to authenticated Finder: {last_error}")


_HEX_PTR_RE = re.compile(r"0x0*[1-9a-fA-F][0-9a-fA-F]*")
_CONTROL_STRIP_APP = "Control Strip Extension"
_CONTROL_STRIP_MAX_AGE_TICKS = 60


def _transient_control_strip_owner(snap: uidump.Snapshot, boot_log: Path | None) -> bool:
    """Return True only when ``snap`` matches a non-modal Control Strip turn after Finder.

    WHY (technical): on 9.2.2, Control Strip Extension takes periodic 30-tick (0.50 s)
    idle callbacks where ``[APP]`` alternates ``Finder`` and ``Control Strip Extension``
    (#3127, #3388).  During those slices ``uidump`` returns Control Strip's untitled
    non-modal document window with an empty menu bar (``ns_ui.A.json`` in ``LC-T2``).
    Corroborating the snapshot's exact window pointer and ``ticks`` against the current
    boot generation's ``[APP]`` stream lets ``recover_finder_desktop()`` retry without
    burning attempt budget, while still failing closed on any modal, unrelated app,
    uncorroborated window, or stuck Control Strip turn (>= 60 guest ticks old).

    WHY (plain): don't fail Desktop recovery just because a poll landed during a brief
    Control Strip idle tick between Finder ticks, and never send keys or accept Desktop
    on a Control Strip frame.

    WHAT THIS DOES NOT ESTABLISH: it does not authorize input or prove Finder will regain
    Desktop; callers must still enforce a bounded deadline and require an authenticated
    Finder snapshot before closing windows or returning Desktop.
    """
    if boot_log is None or not boot_log.is_file():
        return False
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (
        snap.modal_active
        or front is None
        or front.is_dialog
        or any(win.visible and win.is_dialog for win in snap.windows)
        or finder_authenticated(snap)
        or front.title != ""
        or (snap.menu_bar is not None and bool(snap.menu_bar.menus))
        or type(ticks) is not int
    ):
        return False
    ptr = window_ptr(snap, front)
    if ptr is None or not _HEX_PTR_RE.fullmatch(ptr):
        return False
    window = int(ptr, 16)
    text = boot_log.read_text(errors="replace")
    # Same-PID Restart logs concatenate generations whose guest ticks restart at 0;
    # restrict corroboration to the current boot generation.
    reset_marker = "[CUDA] authentic guest RESET acknowledged"
    reset_pos = text.rfind(reset_marker)
    if reset_pos >= 0:
        text = text[reset_pos:]
    if text and not text.endswith("\n"):
        complete, _, pending = text.rpartition("\n")
        if "[APP]" in pending:
            return False
    else:
        complete = text
    events = [ev for line in complete.splitlines() if (ev := observe.parse_app(line)) is not None]
    split = next((index for index, ev in enumerate(events) if ev.ticks > ticks), len(events))
    if split < 2:
        return False
    current = events[split - 1]
    prev = events[split - 2]
    if (
        current.app != _CONTROL_STRIP_APP
        or current.modal
        or current.title != ""
        or not current.win
        or not _HEX_PTR_RE.fullmatch(current.win)
        or int(current.win, 16) != window
        or not (0 <= ticks - current.ticks < _CONTROL_STRIP_MAX_AGE_TICKS)
    ):
        return False
    if (
        prev.app != "Finder"
        or prev.modal
        or not prev.win
        or not _HEX_PTR_RE.fullmatch(prev.win)
        or int(prev.win, 16) == window
    ):
        return False
    for later in events[split:]:
        if later.modal:
            return False
        if later.app == "Finder":
            continue
        if (
            later.app != _CONTROL_STRIP_APP
            or later.title != ""
            or not later.win
            or not _HEX_PTR_RE.fullmatch(later.win)
            or int(later.win, 16) != window
        ):
            return False
    return True


def recover_finder_desktop(vnc: Vnc, ui: Path, artifacts: Path, proc,
                           *, attempts: int = 12, sleep=time.sleep,
                           boot_log: Path | None = None,
                           timeout: float | None = None,
                           monotonic=time.monotonic,
                           poll_interval: float = 0.5,
                           transient_sleep: float = 0.13,
                           max_transient: int = 120) -> uidump.Snapshot:
    """Close only authenticated restored Finder documents until Desktop owns input."""
    last_reason = "no snapshot"
    non_transient_attempts = 0
    closed_documents = 0
    consecutive_transient = 0
    # Enforce a wall-clock deadline whenever `timeout` is explicit or `boot_log` enables
    # transient Control Strip retries; preserve exact attempt-count windows for callers
    # like run_hilite_persistence.py that pass neither (`attempts=40` with slow `sleep`).
    deadline = (
        monotonic() + (timeout if timeout is not None else 30.0)
        if (timeout is not None or boot_log is not None)
        else None
    )
    while non_transient_attempts < attempts:
        if proc.poll() is not None:
            raise RuntimeError("emulator exited while recovering Finder Desktop")
        if deadline is not None:
            remaining = deadline - monotonic()
            if remaining <= 0:
                break
            snap_timeout = min(5.0, max(0.1, remaining))
        else:
            snap_timeout = 5.0
        snap = uidump.snapshot(ui, timeout=snap_timeout)
        front = snap.front_window()
        if (finder_authenticated(snap) and front is not None
                and (front.role == "desktop" or front.title == "Desktop")
                and not front.is_dialog):
            return snap
        if snap.modal_active or (front is not None and front.is_dialog):
            path = artifacts / "post-restart-finder-modal.uidump.json"
            path.write_text(json.dumps(snap.raw, indent=2) + "\n")
            raise TimeoutError(f"Finder modal blocked post-restart recovery; captured {path}")
        closable = (
            finder_authenticated(snap) and front is not None and front.active and front.visible
            and front.window_class == "document" and front.role != "desktop"
            and not front.suspect and bool(front.title)
        )
        if closable:
            path = artifacts / f"post-restart-restored-{closed_documents}.uidump.json"
            path.write_text(json.dumps(snap.raw, indent=2) + "\n")
            vnc.key("super-w")
            closed_documents += 1
            non_transient_attempts += 1
            consecutive_transient = 0
            last_reason = f"closed restored Finder document {front.title!r}"
            sleep(poll_interval)
        elif _transient_control_strip_owner(snap, boot_log):
            # #3388 / #3127: Control Strip idle ticks between Finder records are
            # transient; retry on a short non-harmonic delay without burning the
            # attempt budget, still bounded by `deadline` and `max_transient`.
            consecutive_transient += 1
            last_reason = "transient Control Strip Extension ownership without Finder Desktop recovery"
            if consecutive_transient >= max_transient:
                break
            sleep(transient_sleep)
        else:
            non_transient_attempts += 1
            consecutive_transient = 0
            last_reason = "waiting out nonmodal background ownership"
            sleep(poll_interval)
    raise TimeoutError(f"Finder did not recover exact Desktop: {last_reason}")


def localize_panel_spin(vnc: Vnc, ui: Path, artifacts: Path, proc,
                        volume_name: str, *, arm: str, dwell_seconds: float,
                        panel_open_timeout: float,
                        boot_log: Path, ready_log_offset: int,
                        finder_stabilize_timeout: float = 45.0,
                        monotonic=time.monotonic, sleep=time.sleep) -> dict[str, object]:
    """Run one matched panel-localization arm from the authenticated pre-open anchor."""
    receipt: dict[str, object] = {
        "schemaVersion": 1, "arm": arm, "status": "INCONCLUSIVE",
        "preOpenAuthenticated": False, "memoryOpenAuthenticated": False,
        "actionAttempted": False, "actionFailureReason": None,
        "panelOpenBudgetSeconds": panel_open_timeout,
        "preOpenDurationSeconds": 0.0, "actionWindowDurationSeconds": 0.0,
        "dwellRequestedSeconds": dwell_seconds, "dwellObservedSeconds": 0.0,
        "periodicUidumps": [], "periodicUidumpFailures": [],
        "action": "stop-before-memory-open" if arm == "control" else "open-memory",
        "finderStabilized": False, "finderStabilizationUidumps": [],
        "noForge": "No pane control, Gestalt result, guest memory, or VM preference is written.",
    }

    def capture_periodic(index: int, remaining: float) -> None:
        try:
            snap = uidump.snapshot(ui, timeout=min(1.0, max(0.1, remaining)))
            path = artifacts / f"panel-spin-{arm}-dwell-{index}.uidump.json"
            path.write_text(json.dumps(snap.raw, indent=2) + "\n")
            receipt["periodicUidumps"].append(str(path))
        except (TimeoutError, OSError, AssertionError) as exc:
            receipt["periodicUidumpFailures"].append(str(exc))

    def diagnostic_dwell() -> None:
        start = monotonic()
        deadline = start + dwell_seconds
        next_capture = start
        capture_index = 0
        while monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError("emulator exited during localization dwell")
            if monotonic() >= next_capture:
                capture_periodic(capture_index, deadline - monotonic())
                capture_index += 1
                next_capture += min(5.0, dwell_seconds)
            sleep(min(0.1, max(0.0, deadline - monotonic())))
        receipt["dwellObservedSeconds"] = monotonic() - start

    try:
        pre_open_start = monotonic()
        stable = await_actionable_finder(
            vnc, ui, artifacts, proc, arm=arm,
            timeout=finder_stabilize_timeout, boot_log=boot_log,
            ready_log_offset=ready_log_offset,
            monotonic=monotonic, sleep=sleep)
        receipt["finderStabilized"] = True
        receipt["finderStabilizationUidumps"] = stable
        localization_finder_open_and_wait(
            vnc, ui, proc, volume_name, parent_title="Desktop", window_title=volume_name)
        localization_finder_open_and_wait(
            vnc, ui, proc, "System Folder", parent_title=volume_name,
            window_title="System Folder")
        require_active_finder_parent(ui, "System Folder")
        anchor = open_opaque_finder_child(vnc, ui, proc, "Control Panels")
        anchor_path = artifacts / f"panel-spin-{arm}-pre-open.uidump.json"
        anchor_path.write_text(json.dumps(anchor.raw, indent=2) + "\n")
        receipt["preOpenAuthenticated"] = True
        receipt["preOpenUidump"] = str(anchor_path)
        receipt["preOpenDurationSeconds"] = monotonic() - pre_open_start
        action_start = monotonic()
        if arm == "treatment":
            receipt["actionAttempted"] = True
            try:
                anchor_front = anchor.front_window()
                if anchor_front is None:
                    raise TimeoutError("authenticated pre-open anchor lost its front window")
                require_active_finder_parent(ui, anchor_front.title)
                opened = open_memory_panel(
                    vnc, ui, proc, timeout=panel_open_timeout)
                opened_path = artifacts / "panel-spin-treatment-memory.uidump.json"
                opened_path.write_text(json.dumps(opened.raw, indent=2) + "\n")
                receipt["memoryOpenAuthenticated"] = True
                receipt["memoryUidump"] = str(opened_path)
            except (TimeoutError, OSError, AssertionError) as exc:
                receipt["actionFailureReason"] = str(exc)
        action_deadline = action_start + panel_open_timeout
        while monotonic() < action_deadline:
            if proc.poll() is not None:
                raise RuntimeError("emulator exited during matched action window")
            sleep(min(0.1, max(0.0, action_deadline - monotonic())))
        receipt["actionWindowDurationSeconds"] = monotonic() - action_start

        diagnostic_dwell()
        receipt["status"] = (
            "PASS" if arm == "control" or receipt["memoryOpenAuthenticated"]
            else "INCONCLUSIVE")
    except (TimeoutError, OSError, AssertionError, RuntimeError) as exc:
        receipt["reason"] = str(exc)
        if not receipt["preOpenAuthenticated"] and proc.poll() is None:
            try:
                failed = uidump.snapshot(ui, timeout=3.0)
                failed_path = artifacts / f"panel-spin-{arm}-pre-open-failure.uidump.json"
                failed_path.write_text(json.dumps(failed.raw, indent=2) + "\n")
                receipt["preOpenFailureUidump"] = str(failed_path)
            except (TimeoutError, OSError, AssertionError) as state_exc:
                receipt["preOpenFailureCaptureReason"] = str(state_exc)
            try:
                diagnostic_dwell()
            except RuntimeError as dwell_exc:
                receipt["dwellFailureReason"] = str(dwell_exc)
    return receipt


def await_actionable_finder(vnc: Vnc, ui: Path, artifacts: Path, proc, *, arm: str,
                            timeout: float, boot_log: Path, ready_log_offset: int,
                            stable_samples: int = 3, close_restored_documents: bool = False,
                            monotonic=time.monotonic, sleep=time.sleep) -> list[str]:
    """Sample three fresh Finder Desktop receipts, ending with active Finder ownership."""
    deadline = monotonic() + timeout
    saw_fbc = False
    while monotonic() < deadline:
        post_ready = boot_log.read_text(errors="replace")[ready_log_offset:]
        fbc_seen = False
        for line in post_ready.splitlines():
            if "[APP] frontApp='FBC Indexing Scheduler'" in line:
                fbc_seen = True
            elif (fbc_seen and "[APP] frontApp='Finder'" in line
                  and "title='Desktop'" in line):
                saw_fbc = True
                break
        if saw_fbc:
            break
        if proc.poll() is not None:
            raise RuntimeError("emulator exited before post-READY Finder stabilization")
        sleep(0.3)
    if not saw_fbc:
        raise TimeoutError("post-READY FBC Indexing Scheduler -> Finder/Desktop was not observed")

    vnc.key("esc")
    stable: list[tuple[str, str, int, Path]] = []
    restored_closes = 0
    last_reason = "no snapshot"
    while monotonic() < deadline:
        try:
            snap = uidump.snapshot(ui, timeout=min(3.0, max(0.1, deadline - monotonic())))
            front = snap.front_window()
            nonce = snap.raw.get("nonce")
            ticks = snap.raw.get("ticks")
            ptr = window_ptr(snap, front) if front is not None else None
            visible_dialog = any(win.visible and win.is_dialog for win in snap.windows)
            if snap.raw.get("sysVersion") == "9.2.2" and visible_dialog:
                path = artifacts / f"panel-spin-{arm}-finder-modal.uidump.json"
                path.write_text(json.dumps(snap.raw, indent=2) + "\n")
                raise TimeoutError(
                    f"Finder dialog blocked stabilization; captured {path}")
            restored_document = (
                close_restored_documents and finder_authenticated(snap) and front is not None
                and front.active and front.visible and front.window_class == "document"
                and front.role != "desktop" and not front.suspect and not front.is_dialog
                and bool(front.title)
            )
            if restored_document:
                if restored_closes >= 8:
                    raise TimeoutError("post-restart Finder restored more than 8 documents")
                path = artifacts / f"panel-spin-{arm}-restored-{restored_closes}.uidump.json"
                path.write_text(json.dumps(snap.raw, indent=2) + "\n")
                vnc.key("super-w")
                restored_closes += 1
                stable = []
                last_reason = f"closed late-restored Finder document {front.title!r}"
                sleep(0.5)
                continue
            actionable = (
                finder_authenticated(snap) and front is not None
                and (front.role == "desktop" or front.title == "Desktop")
                and not front.is_dialog and not visible_dialog
                and isinstance(nonce, str) and bool(nonce) and ptr is not None
                and isinstance(ticks, int)
            )
            retryable_background = (
                front is not None and front.visible and front.suspect
                and not snap.modal_active and not front.is_dialog and not visible_dialog
                and front.window_class == "document" and front.title == ""
                and (snap.menu_bar is None or not snap.menu_bar.menus)
                and not finder_authenticated(snap)
            )
            ticks_advance = (
                not stable or 0 < ((ticks - stable[-1][2]) & 0xffffffff) < 0x80000000)
            if actionable and nonce not in {item[0] for item in stable} and ticks_advance:
                if stable and ptr != stable[-1][1]:
                    stable = []
                path = artifacts / f"panel-spin-{arm}-finder-stable-{len(stable)}.uidump.json"
                path.write_text(json.dumps(snap.raw, indent=2) + "\n")
                stable.append((nonce, ptr, ticks, path))
                if len(stable) >= stable_samples:
                    return [str(item[3]) for item in stable]
            elif retryable_background:
                # Control Strip periodically takes the foreground between valid
                # Finder samples.  It is neither counted nor acted through, but
                # discarding prior nonce-fresh Desktop receipts phase-locks this
                # bounded sampler against that authentic background cadence.
                last_reason = "retryable nonmodal background frame"
            else:
                stable = []
                last_reason = "Finder Desktop was modal, transient, or nonce-stale"
        except (TimeoutError, OSError, AssertionError) as exc:
            if str(exc).startswith("Finder dialog blocked stabilization"):
                raise
            stable = []
            last_reason = str(exc)
        if proc.poll() is not None:
            raise RuntimeError("emulator exited while stabilizing Finder")
        sleep(0.3)
    raise TimeoutError(f"actionable Finder did not stabilize: {last_reason}")


def packaged_lease_pid(vm_home: Path, boot_log: Path | None, group: int | None = None) -> int:
    if boot_log is None:
        pid = installer.managed_emulator_pid(vm_home)
    else:
        pid, rundir = installer.managed_emulator_lease(vm_home)
        if rundir is None or (rundir / "boot.log").resolve() != boot_log.resolve():
            raise siliconsheep.AcceptanceError("packaged lease names a different boot log")
    if pid <= 1:
        raise siliconsheep.AcceptanceError("packaged lease names no individually signalable PID")
    if group is not None and os.getpgid(pid) != group:
        raise siliconsheep.AcceptanceError("packaged lease PID is outside the owned launch group")
    return pid


def diagnostic_stop_for_profile(vm_home: Path, proc,
                                boot_log: Path | None = None, *,
                                group: int | None = None) -> dict[str, object]:
    """Host teardown only. Match the private VM HOME and the boot log when one is known."""
    code = proc.poll()
    if code is not None:
        return {"requested": False, "processAlreadyExited": True,
                "supervisorCode": code, "authenticGuestShutdown": False}
    record: dict[str, object] = {
        "signal": "SIGTERM", "requested": False, "authenticGuestShutdown": False,
    }
    try:
        pid = packaged_lease_pid(vm_home, boot_log, group)
        os.kill(pid, signal.SIGTERM)
        record["emulatorPid"] = pid
        record["requested"] = True
        record["supervisorCode"] = proc.wait(timeout=20.0)
    except (OSError, ValueError, subprocess.TimeoutExpired, siliconsheep.AcceptanceError) as exc:
        record["leaseStopError"] = str(exc)
        # A missing lease cannot authorize an individual signal. The caller
        # closes its private launch group even if the packaged parent has exited.
    return record


def finder_shutdown_item(snap: uidump.Snapshot) -> uidump.MenuItem:
    """Return the unique measured Finder Shut Down command, without fuzzy matching.

    The observe-7 READY UIDUMP measured ``Shut Down`` while the later Finder UIDUMP measured
    ``Shut Down ``.  Mac OS removes Sleep when Virtual Memory is off and can publish either Finder
    resource spelling across that transition.  Admit only those two exact labels in Special: a
    global strip would let unrelated whitespace damage masquerade as semantic ownership.
    """
    if snap.menu_bar is None:
        raise AssertionError("no menu bar in snapshot")
    matches = [
        item
        for menu in snap.menu_bar.menus
        if menu.title == "Special" and menu.enabled
        for item in menu.items
        if item.text in ("Shut Down", "Shut Down ")
    ]
    if len(matches) != 1:
        raise AssertionError(
            "expected one measured Finder Special -> Shut Down command; "
            f"found {[(item.index, item.text) for item in matches]}"
        )
    return matches[0]


def finder_shutdown_y(item: uidump.MenuItem) -> int:
    """Map only the two measured 9.2.2 Special-menu inventories to their row centres."""
    measured = {8: 140, 9: 160}
    try:
        return measured[item.index]
    except KeyError as exc:
        raise AssertionError(
            f"unmeasured Finder Shut Down menu index {item.index}; refusing a guessed click"
        ) from exc


class ShutdownOwnershipLost(siliconsheep.AcceptanceError):
    """The guest command no longer belongs to the clone or launch group."""


def finder_shutdown(vnc: Vnc, ui: Path, proc, boot_log: Path, vm_home: Path, *,
                    verify_owner) -> None:
    """Converge on Finder's real Special -> Shut Down command.

    The generic Power-key hook is known to lose its generated dialog on some NewWorld runs
    (#1126). This lane already owns semantic Finder UI, so select the genuine menu command and
    retry only while neither POWERDOWN nor process exit proves that an earlier selection landed.
    """
    # UIDUMP is a diagnostic request serviced by the guest's current application. Observe-8
    # measured one request timing out after Control Panels navigation while Finder and the
    # emulator remained live. Retry the semantic lookup within one bound; a diagnostic timeout
    # must not silently replace an authentic shutdown with host teardown.
    lookup_deadline = time.monotonic() + 60.0
    last_error: Exception | None = None
    while time.monotonic() < lookup_deadline:
        try:
            snap = uidump.snapshot(ui, timeout=3.0)
            shutdown = finder_shutdown_item(snap)
        except (TimeoutError, AssertionError) as exc:
            last_error = exc
            continue
        if not shutdown.enabled:
            raise siliconsheep.AcceptanceError("Finder Special -> Shut Down is disabled")
        shutdown_y = finder_shutdown_y(shutdown)
        break
    else:
        raise siliconsheep.AcceptanceError(
            f"Finder Shut Down menu remained unavailable after panel observation: {last_error}"
        )

    def shutdown_started() -> bool:
        return (
            proc.poll() is not None
            or POWERDOWN in boot_log.read_text(errors="replace")
        )

    def select_owned(*args) -> None:
        # The selection helper can retry. Recheck before every guest gesture.
        verify_owner()
        vnc.menu_select(*args)

    try:
        _finder_shutdown_select(
            SimpleNamespace(menu_select=select_owned),
            item_y=shutdown_y, confirm=shutdown_started, timeout=20.0)
    except ShutdownOwnershipLost:
        raise  # An ownership refusal cannot authorize a different shutdown path.
    except siliconsheep.AcceptanceError:
        # Observe-11 measured five delivered Finder drags that did not dispatch, followed by the
        # established lease-scoped Power-key path completing guest POWERDOWN, NVRAM save, dumps,
        # and supervisor exit 0. Make that authentic path part of this gate instead of invoking
        # that guest request from exception cleanup.
        print("Finder Shut Down did not dispatch; requesting lease-scoped guest shutdown",
              flush=True)
        installer.stop_authentically(
            vm_home, proc, boot_log=boot_log, owned_pid=verify_owner)
    try:
        code = proc.wait(timeout=120.0)
    except subprocess.TimeoutExpired as exc:
        raise siliconsheep.AcceptanceError("authentic Finder shutdown timed out") from exc
    if code != 0:
        raise siliconsheep.AcceptanceError(f"packaged launch supervisor exited {code}")


_finder_shutdown_select = hilite._finder_shutdown_select


def _load_tool_module(name: str, path: Path):
    mod = _TOOL_MODULES.get(name)
    if mod is None:
        spec = importlib.util.spec_from_file_location(name, path)
        if spec is None or spec.loader is None:
            raise RuntimeError(f"cannot load tool module {name} from {path}")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _TOOL_MODULES[name] = mod
    return mod


def dserr_from_boot_log(log_text: str) -> dict[str, object]:
    """Read DSErrCode ($AF0) via ss-screen-verdict.py's authoritative parser."""
    screen = _load_tool_module("ss_screen_verdict_vm", SCREEN_VERDICT)
    return dict(screen.dserr_from_log(log_text))


def inspect_vm_storage(image: Path) -> dict[str, object]:
    """Inspect a stopped HFS/HFS+ disk image for the root '/VM Storage' catalog record."""
    hfs_mod = _load_tool_module("ns_hfs_disk_receipt_vm", HFS_DISK_RECEIPT)
    reader = hfs_mod.Reader(str(image))
    try:
        parts = hfs_mod.parse_apm(reader)
        hfs, vol, _rejected = hfs_mod.select_volume(reader, parts)
        record = vol.catalog_named("VM Storage")
        return {
            "image": str(image),
            "volume": hfs["name"],
            "present": record is not None,
            "record": record,
        }
    finally:
        reader.close()


def _clone_disk_private(source: Path, dest: Path) -> None:
    """Create a private writable clone (APFS copy-on-write when available, else copy2)."""
    dest.parent.mkdir(parents=True, exist_ok=True)
    cp = subprocess.run(["cp", "-c", str(source), str(dest)],
                        capture_output=True, text=True)
    if cp.returncode != 0:
        if dest.exists():
            dest.unlink()
        shutil.copy2(source, dest)


def coherent_vmon_boot_command(
    disk: Path,
    home: Path,
    ui: Path,
    *,
    label: str,
    timeout: int,
    profile: str = COHERENT_VMON_PROFILE,
    slot: int | None = None,
    admit: bool = False,
    extra_overlays: dict[str, str] | None = None,
    pref_overlays: dict[str, str] | None = None,
    native: native_nvram.LaunchInputs | None = None,
) -> list[str]:
    """Assemble the Coherent VM-on `sheep boot` invocation.

    ``native`` (#3422 A) is the run's one native NVRAM device. With mode ``on`` its env
    overlay (NS_NVRAM_NATIVE_WIRE=1) and typed ``--nvram-*`` handoff are added; ``None`` or
    mode ``off`` leaves the command without an NS_NVRAM_NATIVE_WIRE=0 overlay. The caller must
    also pass ``native.pass_fds`` to Popen so the lock FD reaches `sheep boot`.
    ``pref_overlays`` (#3498) forwards repeatable ``--<name> <value>`` overrides to SheepShaver's
    command-line preference parser after the second ``--`` separator, matching ``run_newworld.py``.
    """
    native_on = native is not None and native.mode == "on"
    command = [
        str(SHEEP), "boot",
        "--system", str(disk),
        "--profile", profile,
        "--label", label,
        "--timeout", str(timeout),
    ]
    env_map: dict[str, str] = {
        "HOME": str(home),
        "NS_UI_AUTH": "1",
        "NS_UI_DUMP_DIR": str(ui),
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
        "NS_INPUT_LOCKOUT": "1",
        "NS_FILE_MAPPING_GESTALT_OBSERVER": "1",
        "NS_SHEEPSSL": "0",
        **COHERENT_VMON_ENV,
    }
    native_env = dict(item.split("=", 1) for item in native.env) if native_on else {}
    for key, val in (extra_overlays or {}).items():
        if key == "HOME":
            raise ValueError("HOME is owned by the Coherent VM-on lifecycle runner")
        if key in native_env:
            # The arm is part of the claim: an --env overlay must not silently flip it.
            raise ValueError(f"{key} is owned by --native-nvram")
        env_map[key] = val
    env_map.update(native_env)
    session.apply_console_transport_env(env_map)
    for key, val in env_map.items():
        command += ["--env", f"{key}={val}"]
    emulator_args: list[str] = []
    for key, val in (pref_overlays or {}).items():
        emulator_args += [f"--{key}", val]
    if native_on:
        emulator_args += list(native.trailing)
    # `sheep boot ... -- <slot-wrapper args> -- <emulator args>`: command-line preference
    # overrides (--<name> <value>) and the typed handoff ride in the emulator argv, where
    # sheep validates the NVRAM handoff and keeps its FD across every relaunch.
    if slot is not None:
        command += ["--", "--slot", str(slot)]
        if emulator_args:
            command += ["--", *emulator_args]
    elif emulator_args:
        command += ["--", "--", *emulator_args]
    command = mark_test_boot(command)
    if admit:
        command = [str(BOOT_LOCK), "shared",
                   "--purpose", f"#2871 coherent-vmon {label}", "--", *command]
    return command


def memory_vm_controls(snap: uidump.Snapshot) -> dict[str, object]:
    """Authenticate 9.2.2 Memory DITL 130 VM On/Off radio controls at any screen resolution.

    Verifies exact item indices (2='Virtual Memory', 4='On', 5='Off'), exact relative geometry
    from item 2 (distinguishing Virtual Memory from RAM Disk and Startup Memory Tests), and
    self-authenticating live ControlRecord bounds before exposing screen click centers.
    """
    front = snap.front_window()
    if not (
        snap.raw.get("sysVersion") == "9.2.2"
        and front is not None and front.title == "Memory"
        and front.is_dialog and front.active and front.visible and not front.suspect
    ):
        raise AssertionError("expected the exact active Mac OS 9.2.2 Memory dialog")

    def item_by_index(index: int, item_type: str, text: str) -> uidump.Item:
        matches = [item for item in front.items if item.index == index]
        if len(matches) != 1:
            raise AssertionError(f"Memory item {index} is absent or duplicated")
        item = matches[0]
        if item.type != item_type or item.text != text:
            raise AssertionError(
                f"Memory item {index} did not match {item_type} {text!r}: "
                f"type={item.type!r} text={item.text!r}"
            )
        return item

    hdr = item_by_index(2, "staticText", "Virtual Memory")
    on = item_by_index(4, "control", "On")
    off = item_by_index(5, "control", "Off")
    expected_on = (hdr.rect.left, hdr.rect.top + 20, hdr.rect.left + 37, hdr.rect.top + 32)
    expected_off = (hdr.rect.left, hdr.rect.top + 34, hdr.rect.left + 37, hdr.rect.top + 46)
    actual_on = (on.rect.left, on.rect.top, on.rect.right, on.rect.bottom)
    actual_off = (off.rect.left, off.rect.top, off.rect.right, off.rect.bottom)
    if actual_on != expected_on or actual_off != expected_off:
        raise AssertionError(
            f"Memory Virtual Memory On/Off relative bounds mismatch: "
            f"on={actual_on} (expected {expected_on}), off={actual_off} (expected {expected_off})"
        )
    if on.crect is None or off.crect is None or (
        (on.crect.left, on.crect.top, on.crect.right, on.crect.bottom) != actual_on
        or (off.crect.left, off.crect.top, off.crect.right, off.crect.bottom) != actual_off
    ):
        raise AssertionError("Memory Virtual Memory control rects did not self-authenticate")
    if on.value not in (0, 1) or off.value not in (0, 1):
        raise AssertionError(f"Memory On/Off values are not Boolean: {on.value!r}/{off.value!r}")
    if not on.enabled or not off.enabled:
        raise AssertionError("Memory Virtual Memory On/Off controls are not enabled")
    return {
        "dialogTitle": front.title,
        "dialogPtr": window_ptr(snap, front),
        "nonce": snap.raw.get("nonce"),
        "ticks": snap.raw.get("ticks"),
        "on": {
            "index": on.index, "value": on.value, "enabled": on.enabled,
            "clickPoint": [on.rect.center[0], on.rect.center[1]],
        },
        "off": {
            "index": off.index, "value": off.value, "enabled": off.enabled,
            "clickPoint": [off.rect.center[0], off.rect.center[1]],
        },
        "requestedOn": on.value == 1 and off.value == 0,
        "requestedOff": on.value == 0 and off.value == 1,
    }


def _await_memory_controls(
    ui: Path,
    proc,
    *,
    timeout: float = 15.0,
    sleep=time.sleep,
) -> tuple[uidump.Snapshot, dict[str, object]]:
    """Wait out transient background-app/Finder ticks until the active Memory dialog reads cleanly."""
    deadline = time.monotonic() + timeout
    last_exc: Exception | None = None
    while True:
        try:
            snap = uidump.snapshot(ui, timeout=min(5.0, max(0.5, deadline - time.monotonic())))
            return snap, memory_vm_controls(snap)
        except (TimeoutError, AssertionError, OSError) as exc:
            last_exc = exc
        if proc.poll() is not None:
            raise RuntimeError("emulator exited while reading Memory dialog controls")
        if time.monotonic() >= deadline:
            raise AssertionError(
                f"active Mac OS 9.2.2 Memory dialog did not stabilize within {timeout:.0f}s: {last_exc}"
            )
        sleep(0.3)


def toggle_memory_vm(
    vnc,
    ui: Path,
    proc,
    *,
    target_on: bool,
    artifacts: Path,
    label: str,
    attempts: int = 6,
    settle: float = 1.5,
    sleep=time.sleep,
) -> dict[str, object]:
    """Interactively click Memory's Virtual Memory On or Off radio and converge via UIDUMP."""
    snap, before = _await_memory_controls(ui, proc, timeout=15.0, sleep=sleep)
    (artifacts / f"{label}-memory-before.uidump.json").write_text(
        json.dumps(snap.raw, indent=2) + "\n"
    )
    if hasattr(vnc, "capture"):
        try:
            vnc.capture(str(artifacts / f"{label}-memory-before.png"))
        except Exception:
            pass
    target_key = "requestedOn" if target_on else "requestedOff"
    if before[target_key]:
        return {
            "label": label,
            "targetOn": target_on,
            "before": before,
            "after": before,
            "clickPoint": None,
            "attempts": 0,
            "paneClicked": False,
            "converged": True,
        }
    click_point = tuple(before["on"]["clickPoint"] if target_on else before["off"]["clickPoint"])
    last_state = before
    for attempt in range(1, attempts + 1):
        if proc.poll() is not None:
            raise RuntimeError("emulator exited while toggling Memory Virtual Memory")
        uidump.sync_guest_geometry(vnc, snap)
        if hasattr(vnc, "click_when_converged"):
            vnc.click_when_converged(*click_point, settle=3.0)
        else:
            vnc.click(*click_point, settle=0.5)
        sleep(settle)
        snap, last_state = _await_memory_controls(ui, proc, timeout=15.0, sleep=sleep)
        if last_state[target_key]:
            (artifacts / f"{label}-memory-after.uidump.json").write_text(
                json.dumps(snap.raw, indent=2) + "\n"
            )
            if hasattr(vnc, "capture"):
                try:
                    vnc.capture(str(artifacts / f"{label}-memory-after.png"))
                except Exception:
                    pass
            return {
                "label": label,
                "targetOn": target_on,
                "before": before,
                "after": last_state,
                "clickPoint": [click_point[0], click_point[1]],
                "attempts": attempt,
                "paneClicked": True,
                "converged": True,
            }
    raise siliconsheep.AcceptanceError(
        f"Memory Virtual Memory toggle to {'On' if target_on else 'Off'} did not converge "
        f"after {attempts} click(s): last={last_state}"
    )


def split_same_pid_generations(log_text: str) -> list[str]:
    """Split a same-PID restart boot log into per-generation segments.

    Each `[CUDA] authentic guest RESET acknowledged` line terminates the outgoing generation
    so generation 0..N can be qualified independently without cross-generation bleed.
    """
    segments: list[str] = []
    current: list[str] = []
    for line in log_text.splitlines(keepends=True):
        current.append(line)
        if "[CUDA] authentic guest RESET acknowledged" in line:
            segments.append("".join(current))
            current = []
    if current:
        segments.append("".join(current))
    return segments


def qualify_coherent_vmon_boot(
    log_text: str,
    *,
    expect_vm_active: bool,
    expected_generation: int = 0,
    require_powerdown: bool = False,
    require_reset: bool = False,
    require_dserr_clean: bool = True,
    startup_log: str | None = None,
    dserr: dict[str, object] | None = None,
) -> dict[str, object]:
    """Qualify one Coherent Memory VM-on boot leg (active VM or guest-toggled VM off)."""
    startup = startup_log if startup_log is not None else log_text
    failures: list[str] = []

    sysv922 = "[SYSV] osVersion=0x0922" in log_text
    ready = "[READY] desktop settled" in log_text
    coherent_arch = bool(
        re.search(
            r"^\[ARCHITECTURE\] architecture=coherent\b.*\bvm=on(?:\s|$)",
            startup,
            re.MULTILINE,
        )
    )
    vm_guest_controlled = "[VM-STATE] state=guest-controlled" in log_text
    vm_hybrid_declined = "[VM-STATE] decision=declined" in log_text
    vm_forced_zero = "[VM-STATE] state=forced-zero" in log_text
    wp3_edp_armed = "[WP3-EDP] ARMED" in startup
    wp3_edp_active = "[WP3-EDP] ACTIVE" in log_text
    vm_shadow_declined = "[XLATE] VM-SHADOW DECLINED" in log_text
    vm_shadow_declined_startup = "[XLATE] VM-SHADOW DECLINED" in startup
    vm_shadow_installed = "[NW-VM-SHADOW] INSTALLED" in log_text
    authentic_powerdown = POWERDOWN in log_text
    authentic_reset = "[CUDA] authentic guest RESET acknowledged" in log_text
    gestalt = parse_file_mapping_terminal(log_text, expected_generation=expected_generation)
    dserr_rec = dserr if dserr is not None else dserr_from_boot_log(log_text)

    if not sysv922:
        failures.append("missing [SYSV] osVersion=0x0922")
    if not ready:
        failures.append("missing [READY] desktop settled")
    if not coherent_arch:
        failures.append("missing [ARCHITECTURE] architecture=coherent ... vm=on")
    if not vm_guest_controlled:
        failures.append("missing [VM-STATE] state=guest-controlled")
    if vm_hybrid_declined:
        failures.append("unexpected [VM-STATE] decision=declined on guest-controlled VM-on arm")
    if vm_forced_zero:
        failures.append("unexpected [VM-STATE] state=forced-zero")
    if not wp3_edp_armed:
        failures.append("missing [WP3-EDP] ARMED")
    if not wp3_edp_active:
        failures.append("missing [WP3-EDP] ACTIVE")
    if vm_shadow_installed:
        failures.append("unexpected [NW-VM-SHADOW] INSTALLED under Coherent VM-on")

    if expect_vm_active:
        if expected_generation == 0:
            if not vm_shadow_declined:
                failures.append("missing [XLATE] VM-SHADOW DECLINED for active Coherent VM-on boot")
        else:
            # On same-PID Restart generations > 0, g_ns_vm_page_coord_state is latched once per
            # process so the reloaded NK executes its native stw r9,0x6b0(r1) directly without
            # re-trapping into PPC_OP_NW_VM_SHADOW_PUBLISH; verify process-level decline and that
            # no legacy shadow was installed.
            if not (vm_shadow_declined or vm_shadow_declined_startup):
                failures.append("missing [XLATE] VM-SHADOW DECLINED for same-PID Coherent VM-on process")
    else:
        if vm_shadow_declined:
            failures.append("unexpected [XLATE] VM-SHADOW DECLINED while guest VM was turned Off")

    if gestalt["status"] != "PASS":
        failures.append(f"FILE-MAPPING-GESTALT unqualified: {gestalt['reason']}")
    else:
        fields = gestalt["fields"]
        assert isinstance(fields, dict)
        if expect_vm_active:
            if gestalt["fileMappingOn"] is not True or fields.get("vm_present") != 1:
                failures.append(
                    f"expected VM active Gestalt (fileMappingOn=True, vm_present=1), "
                    f"got fileMappingOn={gestalt['fileMappingOn']} vm_present={fields.get('vm_present')}"
                )
        else:
            if gestalt["fileMappingOn"] is not False or gestalt["capabilityReady"] is not False:
                failures.append(
                    f"expected VM off Gestalt (fileMappingOn=False, capabilityReady=False), "
                    f"got fileMappingOn={gestalt['fileMappingOn']} capabilityReady={gestalt['capabilityReady']}"
                )

    dserr_status = dserr_rec.get("status")
    if require_dserr_clean:
        if dserr_status != "clean":
            failures.append(f"DSErrCode not clean: {dserr_rec}")
    elif dserr_status not in ("clean", "unmeasured"):
        failures.append(f"DSErrCode error observed: {dserr_rec}")

    if require_powerdown and not authentic_powerdown:
        failures.append("missing [CUDA] authentic guest POWERDOWN acknowledged")
    if require_reset and not authentic_reset:
        failures.append("missing [CUDA] authentic guest RESET acknowledged")

    return {
        "status": "PASS" if not failures else "FAIL",
        "expectVmActive": expect_vm_active,
        "expectedGeneration": expected_generation,
        "failures": failures,
        "witnesses": {
            "sysv922": sysv922,
            "ready": ready,
            "coherentArch": coherent_arch,
            "vmGuestControlled": vm_guest_controlled,
            "vmHybridDeclined": vm_hybrid_declined,
            "vmForcedZero": vm_forced_zero,
            "wp3EdpArmed": wp3_edp_armed,
            "wp3EdpActive": wp3_edp_active,
            "vmShadowDeclined": vm_shadow_declined,
            "authenticPowerDown": authentic_powerdown,
            "authenticGuestReset": authentic_reset,
        },
        "gestalt": gestalt,
        "dserr": dserr_rec,
    }


def coherent_panel_failures(panel_receipts: dict[str, object]) -> list[str]:
    failures: list[str] = []
    for key, target_on in (("toggleOff", False), ("toggleOn", True)):
        toggle = panel_receipts.get(key)
        if not (isinstance(toggle, dict) and toggle.get("converged")
                and toggle.get("paneClicked") and toggle.get("targetOn") is target_on):
            failures.append(f"interactive Memory Control Panel toggle "
                            f"{'On' if target_on else 'Off'} was not authenticated")
    re_enabled_panel = panel_receipts.get("reEnabledVerify")
    if not (isinstance(re_enabled_panel, dict) and re_enabled_panel.get("requestedOn") is True):
        failures.append("post-restart Memory Control Panel did not confirm Virtual Memory On")
    return failures


def qualify_coherent_vmon_lifecycle(
    *,
    legs: list[dict[str, object]],
    vm_storage_receipt: dict[str, object],
    source_unchanged: bool | None,
    panel_receipts: dict[str, object],
    restart_mode: str = "same-pid",
) -> dict[str, object]:
    """Join multi-leg Coherent VM-on interactive Memory CP + Restart + VM Storage receipts."""
    failures: list[str] = []
    by_name = {str(leg.get("name")): leg for leg in legs}
    required_legs = (
        ("initial-on", True),
        ("toggled-off", False),
        ("re-enabled-on", True),
    )
    for name, expected_active in required_legs:
        leg = by_name.get(name)
        if leg is None:
            failures.append(f"missing required lifecycle leg {name!r}")
            continue
        if leg.get("expectVmActive") is not expected_active:
            failures.append(f"leg {name!r} had wrong expectVmActive={leg.get('expectVmActive')}")
        if leg.get("status") != "PASS":
            failures.append(f"leg {name!r} failed: {leg.get('failures')}")
    if "persistence-relaunch" in by_name:
        pleg = by_name["persistence-relaunch"]
        if pleg.get("expectVmActive") is not True or pleg.get("status") != "PASS":
            failures.append(f"leg 'persistence-relaunch' failed: {pleg.get('failures')}")

    failures.extend(coherent_panel_failures(panel_receipts))

    after_reenable = vm_storage_receipt.get("afterReEnable")
    if not (isinstance(after_reenable, dict) and after_reenable.get("present") is True
            and isinstance(after_reenable.get("record"), dict)
            and int(after_reenable["record"].get("size", 0)) > 0):
        failures.append("VM Storage missing or zero-sized on disk after re-enabling Virtual Memory")
    if "afterPersistenceRelaunch" in vm_storage_receipt:
        after_persist = vm_storage_receipt["afterPersistenceRelaunch"]
        if not (isinstance(after_persist, dict) and after_persist.get("present") is True
                and isinstance(after_persist.get("record"), dict)
                and int(after_persist["record"].get("size", 0)) > 0):
            failures.append("VM Storage did not persist across fresh reboot")
        elif (isinstance(after_reenable, dict) and isinstance(after_reenable.get("record"), dict)
              and after_persist["record"].get("cnid") != after_reenable["record"].get("cnid")):
            failures.append(
                f"VM Storage CNID changed across reboot: "
                f"{after_reenable['record'].get('cnid')} -> {after_persist['record'].get('cnid')}"
            )

    if source_unchanged is False:
        failures.append("source disk changed during run (clone isolation violated)")

    return {
        "status": "PASS" if not failures else "FAIL",
        "restartMode": restart_mode,
        "failures": failures,
        "legs": legs,
        "panelReceipts": panel_receipts,
        "vmStorage": vm_storage_receipt,
        "sourceUnchanged": source_unchanged,
    }


def _coherent_open_step(
    vnc: Vnc,
    ui: Path,
    proc,
    name: str,
    parent: str,
    *,
    timeout: float = 120.0,
) -> uidump.Snapshot:
    """Converge on window `name` being front, opening from `parent` when `parent` is front."""
    deadline = time.monotonic() + timeout
    last_state = "no snapshot"
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(ui, timeout=5.0)
        except (TimeoutError, OSError, RuntimeError) as exc:
            last_state = repr(exc)
            time.sleep(0.5)
            continue
        front = snap.front_window()
        if (front is not None and front.visible and not front.suspect
                and (front.title == name or (name == "Memory" and "Memory" in front.title))):
            return snap
        parent_front = (
            front is not None and not snap.modal_active and not front.is_dialog
            and finder_authenticated(snap)
            and (front.title == parent or (parent == "Desktop" and front.role == "desktop"))
        )
        if not parent_front:
            last_state = f"front={front.title if front else None!r}; waiting for {parent!r}"
            time.sleep(0.5)
            continue
        try:
            if name == "Control Panels":
                return open_opaque_finder_child(vnc, ui, proc, name, timeout=20.0)
            if name == "Memory":
                return open_memory_panel(vnc, ui, proc, timeout=25.0)
            uidump.finder_open_and_wait(
                vnc, ui, name, window_title=name, parent_title=parent,
                attempts=1, timeout=15.0, alive=lambda: proc.poll() is None,
            )
        except TimeoutError as exc:
            last_state = str(exc)[:140]
    raise siliconsheep.AcceptanceError(
        f"could not open {name!r} from {parent!r} within {timeout:.0f}s: {last_state}"
    )


def _coherent_open_memory(
    vnc: Vnc,
    ui: Path,
    artifacts: Path,
    proc,
    volume_name: str,
    *,
    label: str,
    boot_log: Path | None = None,
) -> uidump.Snapshot:
    # 0.35s / 0.13s polling avoids harmonic phase-lock with Control Strip Extension's 30-tick (0.50s) cadence.
    recover_finder_desktop(
        vnc, ui, artifacts, proc, attempts=60, boot_log=boot_log,
        timeout=45.0, poll_interval=0.35, transient_sleep=0.13,
    )
    for name, parent in (
        (volume_name, "Desktop"),
        ("System Folder", volume_name),
        ("Control Panels", "System Folder"),
        ("Memory", "Control Panels"),
    ):
        snap = _coherent_open_step(vnc, ui, proc, name, parent)
    (artifacts / f"{label}-memory-open.uidump.json").write_text(
        json.dumps(snap.raw, indent=2) + "\n"
    )
    return snap


def _coherent_special_y(snap: uidump.Snapshot, labels: tuple[str, ...]) -> int:
    special = snap.menu_bar.menu("Special") if snap.menu_bar else None
    items = special.items if special else []
    hits = [item for item in items if item.text in labels]
    if len(hits) != 1 or not hits[0].enabled:
        raise AssertionError(f"expected one enabled Special item in {labels}, found {hits}")
    shape = [(item.index, item.text.strip()) for item in items if item.index >= 7]
    valid_shapes = (
        [(7, "Sleep"), (8, "Restart"), (9, "Shut Down")],
        [(7, "Restart"), (8, "Shut Down")],
    )
    if shape not in valid_shapes:
        raise AssertionError(f"unmeasured Special menu shape {shape}")
    return 120 if hits[0].text.strip() == "Restart" else 140


def _coherent_wait_special_y(vnc: Vnc, ui: Path, proc, labels: tuple[str, ...],
                             *, timeout: float = 30.0) -> int:
    deadline = time.monotonic() + timeout
    last_exc: Exception | None = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            snap = uidump.snapshot(ui, timeout=5.0)
            uidump.sync_guest_geometry(vnc, snap)
            if finder_authenticated(snap):
                return _coherent_special_y(snap, labels)
            last_exc = AssertionError("Finder not frontmost")
        except (TimeoutError, AssertionError, OSError) as exc:
            last_exc = exc
        time.sleep(0.5)
    raise siliconsheep.AcceptanceError(f"Finder Special {labels} unavailable: {last_exc}")


def _coherent_lease_pid(boot_log: Path) -> int | None:
    lease = boot_log.parent.parent.parent / "lease"
    if not lease.is_file():
        return None
    fields = newworld.key_value_file(lease)
    if fields.get("rundir") != str(boot_log.parent) or "end" in fields:
        return None
    pid = fields.get("emu_pid", "")
    return int(pid) if pid.isascii() and pid.isdecimal() and int(pid) > 1 else None


def _coherent_vnc_port(boot_log: Path) -> int:
    port_text = newworld.pref_value(boot_log.parent / "prefs", "vncport")
    if not port_text or not port_text.isdigit():
        raise siliconsheep.AcceptanceError(f"invalid vncport in {boot_log.parent / 'prefs'}")
    return int(port_text)


def _coherent_stop_own(proc, boot_log: Path | None) -> None:
    try:
        if boot_log is not None:
            lease = boot_log.parent.parent.parent / "lease"
            if lease.is_file():
                fields = newworld.key_value_file(lease)
                pid = fields.get("wrapper_pid", "")
                if (fields.get("rundir") == str(boot_log.parent)
                        and "end" not in fields
                        and pid.isascii() and pid.isdecimal() and int(pid) > 1):
                    try:
                        os.kill(int(pid), signal.SIGTERM)
                    except ProcessLookupError:
                        pass
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                pass


def _coherent_shutdown(vnc: Vnc, ui: Path, proc, reader, boot_log: Path,
                       *, timeout: float) -> dict[str, object]:
    def started() -> bool:
        return proc.poll() is not None or POWERDOWN in boot_log.read_text(errors="replace")

    how = "finder-menu"
    try:
        item_y = _coherent_wait_special_y(vnc, ui, proc, ("Shut Down", "Shut Down "))
        _finder_shutdown_select(vnc, item_y=item_y, confirm=started, timeout=30.0, settle=10.0)
    except Exception:
        pid = _coherent_lease_pid(boot_log)
        if pid is None:
            raise siliconsheep.AcceptanceError("no lease-matched emulator PID for Shut Down")
        os.kill(pid, signal.SIGUSR1)
        how = "power-key-sigusr1"
    waited = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(proc),
        read_log=shutdown_wait.LogTail(boot_log).read,
        policy=shutdown_wait.WaitPolicy.for_base(timeout),
    )
    code = proc.wait(timeout=60)
    reader.thread.join(timeout=5.0)
    return {"how": how, "exitCode": code, "wait": waited.to_dict()}


def _coherent_wait_ready_count(boot_log: Path, count: int, timeout: float, proc) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = boot_log.read_text(errors="replace") if boot_log.is_file() else ""
        if text.count("[READY] desktop settled") >= count:
            return text
        if proc.poll() is not None:
            raise siliconsheep.AcceptanceError(
                f"emulator exited (code={proc.poll()}) before [READY] #{count}"
            )
        time.sleep(0.5)
    raise siliconsheep.AcceptanceError(f"timed out after {timeout:.0f}s waiting for [READY] #{count}")


def _coherent_wait_new_boot_log(reader, proc, seen: set[Path],
                                timeout: float = 90.0) -> Path:
    deadline = time.monotonic() + timeout
    seen_resolved = {p.resolve() for p in seen}
    while time.monotonic() < deadline:
        for line in reversed(reader.text().splitlines()):
            candidate = newworld.launch_log_from_line(line)
            if candidate is not None and candidate.resolve() not in seen_resolved:
                seen.add(candidate.resolve())
                return candidate
        if proc.poll() is not None:
            raise siliconsheep.AcceptanceError(
                f"launcher exited (code={proc.poll()}) before publishing a new boot log"
            )
        time.sleep(0.2)
    raise siliconsheep.AcceptanceError("timed out waiting for a distinct post-restart boot log")


def coherent_native_witness(native: native_nvram.LaunchInputs,
                            leg_logs: list[tuple[str, str]],
                            expected_legs: tuple[str, ...]) -> dict[str, object]:
    """Per-leg native NVRAM arm witnesses for the Coherent VM-on lifecycle (#3422 A).

    Technical: legs 1-3 share one same-PID `sheep boot` process (`same-pid-all`), followed
    optionally by a fresh `sheep boot` for leg 4 (`persistence-relaunch`), and both carry
    the SAME device handoff. Each captured process boot log must show the engine's
    `[NVRAM-NATIVE-WIRE] OWNER admitted` line (ON) or no wire line at all (OFF). A leg that
    is expected but absent counts as unproven. Plain: one boot admitting the device says
    nothing about the next; a Mac that silently lost its NVRAM after Restart must not pass.

    Not established: which persistence source the guest read, or that the Store is valid;
    the stopped-Store check (`store_witness`) is applied separately after the last clean stop.
    """
    texts = dict(leg_logs)
    legs: dict[str, object] = {}
    unproven: list[str] = []
    for name in expected_legs:
        if name not in texts:
            legs[name] = {"mode": native.mode, "ok": False, "reason": "leg boot log not captured"}
        else:
            legs[name] = native_nvram.witness(texts[name], native.mode)
        if not legs[name]["ok"]:
            unproven.append(f"{name}: {legs[name]['reason']}")
    record: dict[str, object] = {**native.record(), "legs": legs}
    if unproven:
        record["unproven"] = unproven
    return record


def coherent_native_verdict(verdict: str, record: dict[str, object]) -> tuple[str, list[str]]:
    """Apply the native arm on top of the unchanged lifecycle judge; never turns FAIL to PASS.

    An unproven leg, or a Store this harness could not read, is UNMEASURED; a readable
    stopped Store with no valid bank after clean wire-on boots is a product FAIL.
    """
    if verdict != "PASS":
        return verdict, []
    unproven = record.get("unproven")
    if unproven:
        return "UNMEASURED", list(unproven)  # type: ignore[arg-type]
    store = record.get("store")
    if record.get("mode") == "on":
        if not isinstance(store, dict):
            return "UNMEASURED", ["stopped native NVRAM Store was not read"]
        if not store.get("ok"):
            return ("FAIL" if store.get("readable") else "UNMEASURED"), [str(store.get("reason"))]
    return verdict, []


def run_coherent_vmon_lifecycle(args, extra_overlays: dict[str, str],
                                native: native_nvram.LaunchInputs | None = None) -> int:
    """Opt-in #2871 Stage 4 Coherent VM-on interactive Memory CP + Restart + VM Storage lane."""
    native = native or native_nvram.LaunchInputs("off")
    source = args.source.expanduser().resolve()
    if not source.is_file():
        raise siliconsheep.AcceptanceError(f"installed 9.2.2 source disk is absent: {source}")
    work = args.work or Path(tempfile.mkdtemp(prefix="newworld-coherent-vmon-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts, ui, home = work / "artifacts", work / "ui", work / "home"
    artifacts.mkdir(exist_ok=True)
    ui.mkdir(exist_ok=True)
    home.mkdir(exist_ok=True)
    clone = work / "system.dsk"
    source_size = source.stat().st_size
    source_sha = imported.sha256(source)
    _clone_disk_private(source, clone)
    volume_name = boot_volume_name(clone)

    pref_overlays = parse_pref_overlays(list(getattr(args, "pref", [])))
    vm_storage_receipt: dict[str, object] = {"initial": inspect_vm_storage(clone)}
    panel_receipts: dict[str, object] = {}
    leg_logs: list[dict[str, object]] = []
    evidence: dict[str, object] = {
        "schemaVersion": 2,
        "mode": "coherent-vmon-lifecycle",
        "arm": (f"v02.28 x Coherent VM-on (restart=same-pid) x private 9.2.2 "
                f"clone x native NVRAM {native.mode}"),
        "verdict": "FAIL",
        "source": str(source),
        "sourceSha256": source_sha,
        "clone": str(clone),
        "bootVolume": volume_name,
        "restartMode": "same-pid",
        "slot": args.slot,
        "overlays": {**COHERENT_VMON_ENV, **extra_overlays},
        "prefs": dict(pref_overlays),
        "nativeNvram": native.record(),
    }
    native_leg_logs: list[tuple[str, str]] = []
    evidence_path = artifacts / "coherent-vmon-lifecycle.json"
    proc = None
    vnc = None
    current_log: Path | None = None
    try:
        label1 = f"vmon-life-{uuid.uuid4().hex[:6]}"
        cmd1 = coherent_vmon_boot_command(
            clone, home, ui, label=label1, timeout=args.boot_timeout,
            slot=args.slot, admit=args.admit,
            extra_overlays=extra_overlays, pref_overlays=pref_overlays, native=native,
        )
        print(f"[VMON-E2E] launching leg 1..3 (same-pid): {' '.join(cmd1)}", flush=True)
        proc = subprocess.Popen(
            cmd1, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, bufsize=1, env={**os.environ, "PYTHONUNBUFFERED": "1"},
            pass_fds=native.pass_fds,
        )
        reader = run_newworld.OutputReader(proc)

        seen_logs: set[Path] = set()

        # --- Leg 1: Initial Coherent VM-on -> Memory CP -> click Off -> Restart ---
        boot1_log = _coherent_wait_new_boot_log(reader, proc, seen_logs, timeout=90.0)
        current_log = boot1_log
        _coherent_wait_ready_count(boot1_log, 1, args.ready_timeout, proc)
        time.sleep(8.0)
        legacy = _coherent_vnc_port(boot1_log) if session.resolve_console_transport() == "vnc" else None
        vnc = session.open_console_for_log(boot1_log, legacy_port=legacy, vnc_factory=Vnc)
        _coherent_open_memory(
            vnc, ui, artifacts, proc, volume_name, label="leg1-initial-on", boot_log=boot1_log,
        )
        panel_receipts["toggleOff"] = toggle_memory_vm(
            vnc, ui, proc, target_on=False, artifacts=artifacts, label="leg1-toggle-off",
        )
        close_memory_to_finder(vnc, ui, proc)
        recover_finder_desktop(
            vnc, ui, artifacts, proc, attempts=30, boot_log=boot1_log,
            timeout=45.0, poll_interval=0.35, transient_sleep=0.13,
        )
        reset_y = _coherent_wait_special_y(vnc, ui, proc, ("Restart",))
        _finder_shutdown_select(
            vnc, item_y=reset_y,
            confirm=lambda: (
                proc.poll() is not None
                or boot1_log.read_text(errors="replace").count(
                    "[CUDA] authentic guest RESET acknowledged"
                ) >= 1
            ),
            timeout=60.0, settle=12.0,
        )
        print("[VMON-E2E] leg 1 Restart acknowledged", flush=True)

        # --- Leg 2: Post-Restart VM Off -> Memory CP -> click On -> Restart ---
        boot2_log = boot1_log
        _coherent_wait_ready_count(boot1_log, 2, args.ready_timeout, proc)
        time.sleep(8.0)
        _coherent_open_memory(
            vnc, ui, artifacts, proc, volume_name, label="leg2-toggled-off", boot_log=boot2_log,
        )
        panel_receipts["toggleOn"] = toggle_memory_vm(
            vnc, ui, proc, target_on=True, artifacts=artifacts, label="leg2-toggle-on",
        )
        close_memory_to_finder(vnc, ui, proc)
        recover_finder_desktop(
            vnc, ui, artifacts, proc, attempts=30, boot_log=boot2_log,
            timeout=45.0, poll_interval=0.35, transient_sleep=0.13,
        )
        reset_y2 = _coherent_wait_special_y(vnc, ui, proc, ("Restart",))
        _finder_shutdown_select(
            vnc, item_y=reset_y2,
            confirm=lambda: (
                proc.poll() is not None
                or boot2_log.read_text(errors="replace").count(
                    "[CUDA] authentic guest RESET acknowledged"
                ) >= 2
            ),
            timeout=60.0, settle=12.0,
        )
        print("[VMON-E2E] leg 2 Restart acknowledged", flush=True)

        # --- Leg 3: Post-Restart VM back On -> verify Memory CP On -> Shut Down ---
        boot3_log = boot1_log
        _coherent_wait_ready_count(boot1_log, 3, args.ready_timeout, proc)
        time.sleep(8.0)
        _coherent_open_memory(
            vnc, ui, artifacts, proc, volume_name, label="leg3-reenabled-on", boot_log=boot3_log,
        )
        _, panel_receipts["reEnabledVerify"] = _await_memory_controls(ui, proc, timeout=15.0)
        close_memory_to_finder(vnc, ui, proc)
        # Boot and panel witnesses are available while the guest is running. POWERDOWN,
        # the complete AF0 exit block and the disk catalog are scored after the request.
        live_segments = split_same_pid_generations(boot3_log.read_text(errors="replace"))
        pre_shutdown = []
        failures = coherent_panel_failures(panel_receipts)
        for generation, active in enumerate((True, False, True)):
            segment = live_segments[generation] if generation < len(live_segments) else ""
            leg = qualify_coherent_vmon_boot(
                segment, expect_vm_active=active, expected_generation=generation,
                require_reset=generation < 2, require_dserr_clean=False,
                startup_log=live_segments[0] if live_segments else "",
            )
            pre_shutdown.append(leg)
            failures.extend(leg["failures"])
        evidence["preShutdownLegs"] = pre_shutdown
        if failures:
            raise siliconsheep.AcceptanceError("; ".join(failures))
        if proc.poll() is not None:
            raise siliconsheep.AcceptanceError("VM re-enable guest exited before Shut Down")
        shutdown3 = _coherent_shutdown(
            vnc, ui, proc, reader, boot3_log, timeout=args.shutdown_timeout,
        )
        evidence["shutdownLeg3"] = shutdown3
        if shutdown3["exitCode"] != 0 or shutdown3.get("wait", {}).get("outcome") == "timeout":
            raise siliconsheep.AcceptanceError(f"VM re-enable Shut Down failed: {shutdown3}")
        vnc.close(shutdown_reactor=False)
        vnc = None
        proc = None

        # Copy logs and inspect VM Storage on the stopped clone
        raw_all = boot1_log.read_text(errors="replace")
        native_leg_logs.append(("same-pid-all", raw_all))
        retained_all = artifacts / "same-pid-all.boot.log"
        retained_all.write_text(raw_all)
        segs = split_same_pid_generations(raw_all)
        startup_seg = segs[0] if segs else raw_all
        for gen, (name, active, req_reset, req_pd) in enumerate((
            ("initial-on", True, True, False),
            ("toggled-off", False, True, False),
            ("re-enabled-on", True, False, True),
        )):
            seg = segs[gen] if gen < len(segs) else ""
            q = qualify_coherent_vmon_boot(
                seg, expect_vm_active=active, expected_generation=gen,
                require_powerdown=req_pd, require_reset=req_reset,
                require_dserr_clean=req_pd, startup_log=startup_seg,
            )
            q.update(name=name, bootLog=str(boot1_log), retainedLog=str(retained_all))
            leg_logs.append(q)

        vm_storage_receipt["afterReEnable"] = inspect_vm_storage(clone)
        print(f"[VMON-E2E] after leg 3 VM Storage: {vm_storage_receipt['afterReEnable']}", flush=True)
        # --- Leg 4: Fresh independent process relaunch proving VM Storage persistence ---
        if not args.skip_persistence_relaunch:
            # A failed stopped-disk check or earlier shutdown cannot authorize another leg.
            # The source hash is checked once all the guest work is finished.
            prefix = qualify_coherent_vmon_lifecycle(
                legs=leg_logs, vm_storage_receipt=vm_storage_receipt, source_unchanged=None,
                panel_receipts=panel_receipts,
            )
            if prefix["failures"]:
                raise siliconsheep.AcceptanceError("; ".join(prefix["failures"]))
            label4 = f"vmon-persist-{uuid.uuid4().hex[:6]}"
            cmd4 = coherent_vmon_boot_command(
                clone, home, ui, label=label4, timeout=args.boot_timeout,
                slot=args.slot, admit=args.admit,
                extra_overlays=extra_overlays, pref_overlays=pref_overlays, native=native,
            )
            print(f"[VMON-E2E] launching leg 4 (persistence relaunch): {' '.join(cmd4)}", flush=True)
            current_log = None
            proc = subprocess.Popen(
                cmd4, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, bufsize=1, env={**os.environ, "PYTHONUNBUFFERED": "1"},
                pass_fds=native.pass_fds,
            )
            reader4 = run_newworld.OutputReader(proc)
            boot4_log = _coherent_wait_new_boot_log(reader4, proc, set(), timeout=90.0)
            current_log = boot4_log
            _coherent_wait_ready_count(boot4_log, 1, args.ready_timeout, proc)
            time.sleep(8.0)
            legacy4 = _coherent_vnc_port(boot4_log) if session.resolve_console_transport() == "vnc" else None
            vnc = session.open_console_for_log(boot4_log, legacy_port=legacy4, vnc_factory=Vnc)
            live_leg4 = qualify_coherent_vmon_boot(
                boot4_log.read_text(errors="replace"), expect_vm_active=True,
                require_dserr_clean=False,
            )
            evidence["preShutdownLeg4"] = live_leg4
            if live_leg4["status"] != "PASS":
                raise siliconsheep.AcceptanceError("; ".join(live_leg4["failures"]))
            if proc.poll() is not None:
                raise siliconsheep.AcceptanceError("VM persistence guest exited before Shut Down")
            shutdown4 = _coherent_shutdown(
                vnc, ui, proc, reader4, boot4_log, timeout=args.shutdown_timeout,
            )
            evidence["shutdownLeg4"] = shutdown4
            if shutdown4["exitCode"] != 0 or shutdown4.get("wait", {}).get("outcome") == "timeout":
                raise siliconsheep.AcceptanceError(f"VM persistence Shut Down failed: {shutdown4}")
            vnc.close(shutdown_reactor=False)
            vnc = None
            proc = None
            raw4 = boot4_log.read_text(errors="replace")
            native_leg_logs.append(("persistence-relaunch", raw4))
            retained4 = artifacts / "leg4-persistence-relaunch.boot.log"
            retained4.write_text(raw4)
            q4 = qualify_coherent_vmon_boot(
                raw4, expect_vm_active=True, expected_generation=0,
                require_powerdown=True, require_reset=False, require_dserr_clean=True,
            )
            q4.update(name="persistence-relaunch", bootLog=str(boot4_log),
                      retainedLog=str(retained4),
                      bootLogReceipts=fast_path.receipts(raw4, runner="coherent-vmon-persist"))
            leg_logs.append(q4)
            vm_storage_receipt["afterPersistenceRelaunch"] = inspect_vm_storage(clone)
            print(f"[VMON-E2E] after leg 4 VM Storage: {vm_storage_receipt['afterPersistenceRelaunch']}", flush=True)

        source_unchanged = (
            source.stat().st_size == source_size and imported.sha256(source) == source_sha
        )
        qualified = qualify_coherent_vmon_lifecycle(
            legs=leg_logs,
            vm_storage_receipt=vm_storage_receipt,
            source_unchanged=source_unchanged,
            panel_receipts=panel_receipts,
            restart_mode="same-pid",
        )
        evidence.update(qualified)
        evidence["verdict"] = qualified["status"]
        expected_legs = ("same-pid-all",) + (
            () if args.skip_persistence_relaunch else ("persistence-relaunch",))
        native_record = coherent_native_witness(native, native_leg_logs, expected_legs)
        if native.mode == "on":
            # Every leg has exited cleanly here, so the bundle lease is idle and the
            # Store holds what the last guest wrote.
            native_record["store"] = native_nvram.store_witness(native)
        evidence["nativeNvram"] = native_record
        evidence["verdict"], native_reasons = coherent_native_verdict(
            str(evidence["verdict"]), native_record)
        if native_reasons:
            evidence["nativeNvramReasons"] = native_reasons
    except Exception as exc:
        evidence["verdict"] = "FAIL"
        evidence["error"] = str(exc)
        if current_log is not None:
            evidence["failureBootLog"] = str(current_log)
        evidence["legs"] = leg_logs
        evidence["panelReceipts"] = panel_receipts
        evidence["vmStorage"] = vm_storage_receipt
    finally:
        if vnc is not None:
            try:
                vnc.close(shutdown_reactor=False)
            except Exception:
                pass
        if proc is not None and proc.poll() is None:
            try:
                _coherent_stop_own(proc, current_log)
            except OSError as exc:
                evidence["diagnosticStopError"] = str(exc)
        if evidence.get("verdict") == "PASS" and not args.keep_clone and clone.exists():
            clone.unlink()
        evidence_path.write_text(json.dumps(evidence, indent=2) + "\n")
    print(f"COHERENT-VMON: {evidence['verdict']} restart=same-pid "
          f"native_nvram={native.mode} evidence={evidence_path}", flush=True)
    return {"PASS": 0, "UNMEASURED": 4}.get(str(evidence["verdict"]), 1)


def _coherent_unmeasured(work: Path, mode: str, reason: str) -> int:
    """Native arm could not be set up: record UNMEASURED evidence; never PASS (#3422 A)."""
    artifacts = work / "artifacts"
    artifacts.mkdir(parents=True, exist_ok=True)
    evidence_path = artifacts / "coherent-vmon-lifecycle.json"
    evidence_path.write_text(json.dumps({
        "schemaVersion": 2, "mode": "coherent-vmon-lifecycle", "verdict": "UNMEASURED",
        "nativeNvram": {"mode": mode}, "error": reason}, indent=2) + "\n")
    print(f"COHERENT-VMON: UNMEASURED native_nvram={mode} {reason} evidence={evidence_path}",
          flush=True)
    return 4


def _coherent_native_entry(args, raw_argv: list[str],
                           extra_overlays: dict[str, str]) -> int:
    """Run the lifecycle with native NVRAM resolved (#3422 A).

    Technical: ON re-runs this script as the shared creator's child (`silicon-sheep
    --nvram-exec --create`) with --work pinned, so the device bundle lives in this run's
    work directory and the bundle lease is held across all four legs. OFF runs the lifecycle
    directly with no overlay. Plain: one private NVRAM device for the whole lifecycle, as
    one SheepStation Mac keeps one NVRAM across Restart and a fresh launch.
    """
    if args.native_nvram == "on" and not native_nvram.wrapped():
        work = (args.work or Path(tempfile.mkdtemp(prefix="newworld-coherent-vmon-"))).resolve()
        try:
            code = native_nvram.wrap([*raw_argv, "--work", str(work)],
                                     Path(__file__).resolve(), work / "native-nvram")
        except native_nvram.Unavailable as exc:
            return _coherent_unmeasured(work, "on", str(exc))
        if native_nvram.refused(code):
            return _coherent_unmeasured(work, "on", "native NVRAM creator refused the launch")
        return code
    try:
        native = native_nvram.launch_inputs(args.native_nvram)
    except native_nvram.Unavailable as exc:
        work = (args.work or Path(tempfile.mkdtemp(prefix="newworld-coherent-vmon-"))).resolve()
        return _coherent_unmeasured(work, args.native_nvram, str(exc))
    return run_coherent_vmon_lifecycle(args, extra_overlays, native)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, default=Path(os.environ.get(
        "NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE)))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    # Branch-tip controls measured Finder READY at 364.8, 400.9, and 429.1 seconds on this
    # shared host. Keep enough variance headroom that continued progress is not called a boot
    # wall merely because one healthy run crosses the earlier 420-second cutoff.
    parser.add_argument("--ready-timeout", type=float, default=600.0)
    parser.add_argument("--localize-panel-spin", choices=("control", "treatment"))
    parser.add_argument(
        "--qualify-pending-on-restart", action="store_true",
        help=("observe the exact pending Memory On state, then qualify one authentic "
              "packaged-product Restart without clicking the pane"),
    )
    parser.add_argument("--panel-spin-dwell", type=float, default=60.0)
    parser.add_argument("--panel-open-timeout", type=float, default=25.0)
    parser.add_argument("--finder-stabilize-timeout", type=float, default=45.0)
    parser.add_argument("--env", action="append", default=[], metavar="K=V",
                        help="repeatable explicit emulator overlay for localization")
    parser.add_argument("--pref", action="append", default=[], metavar="NAME=VALUE",
                        help="repeatable SheepShaver preference override for --coherent-vmon-lifecycle")
    parser.add_argument(
        "--coherent-vmon-lifecycle", action="store_true",
        help=("opt-in #2871 Coherent VM-on interactive Memory CP ON/OFF + Restart + "
              "VM Storage persistence lifecycle (default OFF; uses sheep boot on private clone)"),
    )
    parser.add_argument("--slot", type=int, choices=range(8), default=None,
                        help="explicit ss-slot-boot slot index for --coherent-vmon-lifecycle")
    parser.add_argument("--admit", action=argparse.BooleanOptionalAction, default=True,
                        help="wrap launches with ns-boot-lock.sh shared (default: --admit; pass --no-admit under make)")
    parser.add_argument("--skip-persistence-relaunch", action="store_true",
                        help="skip leg 4 fresh-process VM Storage persistence relaunch")
    parser.add_argument("--boot-timeout", type=int, default=900,
                        help="per-launch slot wrapper timeout in seconds for --coherent-vmon-lifecycle")
    parser.add_argument("--shutdown-timeout", type=float, default=120.0,
                        help="Shut Down wait budget in seconds for --coherent-vmon-lifecycle")
    parser.add_argument("--keep-clone", action="store_true",
                        help="retain private cloned disk after PASS for inspection")
    # #3422 A: applies to --coherent-vmon-lifecycle only. The legacy SheepStation modes
    # create their Mac through the packaged app, which owns its own device decision.
    native_nvram.add_argument(parser)
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    args = parser.parse_args(argv)
    if args.panel_spin_dwell < 0.1 or args.panel_spin_dwell > 600.0:
        parser.error("--panel-spin-dwell must be between 0.1 and 600 seconds")
    if args.panel_open_timeout < 0.1 or args.panel_open_timeout > 120.0:
        parser.error("--panel-open-timeout must be between 0.1 and 120 seconds")
    if args.finder_stabilize_timeout < 1.0 or args.finder_stabilize_timeout > 180.0:
        parser.error("--finder-stabilize-timeout must be between 1 and 180 seconds")
    if args.qualify_pending_on_restart and args.localize_panel_spin:
        parser.error("--qualify-pending-on-restart cannot be combined with panel localization")
    if args.coherent_vmon_lifecycle and (args.qualify_pending_on_restart or args.localize_panel_spin):
        parser.error("--coherent-vmon-lifecycle cannot be combined with legacy SheepStation modes")
    if args.pref and not args.coherent_vmon_lifecycle:
        parser.error("--pref requires --coherent-vmon-lifecycle")
    try:
        extra_overlays = parse_env_overlays(args.env)
        parse_pref_overlays(args.pref)
    except argparse.ArgumentTypeError as exc:
        parser.error(str(exc))

    if args.coherent_vmon_lifecycle:
        return _coherent_native_entry(args, raw_argv, extra_overlays)

    source = args.source.expanduser().resolve()
    if not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}"
        )
    work = args.work or Path(tempfile.mkdtemp(prefix="newworld-vm-observe-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts, ui, library = work / "artifacts", work / "ui", work / "VMs"
    artifacts.mkdir(exist_ok=True)
    ui.mkdir(exist_ok=True)
    source_size = source.stat().st_size
    source_sha = imported.sha256(source)
    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    if session.resolve_console_transport() != "vnc":
        adapter.console_owner_pid = os.getpid()
    request = work / "create.json"
    imported.create_request(request, source)
    created = adapter.create(request)
    (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")
    profile = created["profile"]
    vm_id = str(profile["id"])
    adapter.set_sheepssl(vm_id, "off")
    configured = adapter.set_graphics_adapter(vm_id, "default")
    profile = configured["profile"]
    if profile.get("ati_graphics") or profile.get("r100_graphics"):
        raise siliconsheep.AcceptanceError(
            "packaged VM did not persist the default-display treatment"
        )
    adapter.disconnect_shared_folder(vm_id)
    vm_home = library / vm_id
    identity = validate_managed_clone(profile, vm_home, source, source_sha)
    volume_name = boot_volume_name(Path(str(identity["systemDisk"])))
    require_no_optical_prefs(vm_home / "prefs")
    require_extfs_disabled(vm_home / "prefs")
    port = optical.isolate_vnc_port(vm_home)
    overlays = launch_overlays(ui)
    overlays.update(extra_overlays)
    evidence: dict[str, object] = {
        "schemaVersion": 1,
        "verdict": "INCONCLUSIVE",
        "configuration": {
            "overlays": overlays, "opticalAttached": False,
            "identity": identity, "vncPort": port, "bootVolume": volume_name,
        },
        "memoryPanel": {"status": "not-attempted", "toggleState": "UNKNOWN"},
        "panelSpinLocalization": {"status": "not-requested"},
        "noForge": (
            "The runner configures only host-side emulator isolation (default display, no ExtFS), "
            "imports a private disk, reads Gestalt, and captures UI. It does not click a Memory "
            "pane control, alter guest PRAM/NVRAM, register a selector, or write guest memory."
        ),
    }
    evidence_path = artifacts / "virtual-memory-observation.json"
    proc = None
    boot_log = None
    vnc = None
    try:
        # The Rust acceptance parent does not forward TERM. Keep it, the slot
        # launcher, and its emulator in a private group from the first spawn.
        proc = adapter.launch(
            vm_id, overlays, launcher=lambda command, **kwargs: launch_custody.LaunchCustody(
                command, directory=artifacts / f"launch-custody-{uuid.uuid4().hex}", **kwargs))
        reader = run_newworld.OutputReader(proc)
        boot_log = installer.wait_for_packaged_boot_log(vm_home, proc, timeout=45.0)
        if boot_log is None:
            raise siliconsheep.AcceptanceError("VM observation did not publish a boot log")
        evidence["bootLog"] = str(boot_log)
        # The slot can create boot.log just before it appends emu_pid to the lease.
        deadline = time.monotonic() + 5.0
        while True:
            try:
                packaged_lease_pid(vm_home, boot_log, proc.pid)
                proc.bound()
                break
            except (OSError, ValueError, siliconsheep.AcceptanceError):
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)

        def verify_shutdown_owner(log: Path) -> int:
            if proc.poll() is not None or not identity_unchanged(identity):
                raise ShutdownOwnershipLost("guest shutdown lost managed clone identity")
            try:
                return packaged_lease_pid(vm_home, log, proc.pid)
            except (OSError, ValueError, siliconsheep.AcceptanceError) as exc:
                raise ShutdownOwnershipLost(str(exc)) from exc

        text, ready = run_newworld.wait_for_text(
            boot_log, "[READY] desktop settled", args.ready_timeout, proc,
        )
        if ready is None or "[SYSV] osVersion=0x0922" not in text:
            # A guest can miss [READY] not because it stalled but because it is PARKED on a blocking
            # modal alert -- e.g. the VM-off "There is not enough Virtual Memory to continue booting
            # with extensions enabled ..." StopAlert. [READY] by construction never fires there
            # (settled requires !modal), so the log-only heuristic scores an alive, input-blocked
            # guest identically to a real hang. Ask the UI-introspection snapshot which it is and, if
            # a dismiss-button dialog is frontmost, report that DISTINCT state (with the alert text)
            # instead of a false stall. See sse2e/modal_alert.py + docs/UI-INTROSPECTION.md.
            if ready is None and proc.poll() is None:
                verdict = modal_alert.detect_live(ui, timeout=8.0)
                if verdict.awaiting_input:
                    print(verdict.log_line(), flush=True)
                    snap_src = ui / "ns_ui.A.json"
                    if snap_src.exists():
                        (artifacts / "modal-awaiting-input.uidump.json").write_text(
                            snap_src.read_text(errors="replace"))
                    evidence["bootOutcome"] = {"state": "modal-awaiting-input", **verdict.to_dict()}
                    raise siliconsheep.AcceptanceError(
                        "VM observation parked on a modal alert awaiting input: "
                        f"{verdict.text or verdict.title!r}")
            raise siliconsheep.AcceptanceError("VM observation did not authenticate 9.2.2 Finder READY")
        if "[ATAPI-SHARED]" in text or "NS_M18_ATAPI_IMAGE" in text:
            raise siliconsheep.AcceptanceError("VM observation unexpectedly attached optical media")
        if not extfs_isolated(text):
            raise siliconsheep.AcceptanceError("VM observation unexpectedly mounted ExtFS")
        if "DEV_ATI" in text or "[ATI-APER]" in text or "[ATI-MODE]" in text:
            raise siliconsheep.AcceptanceError("VM observation unexpectedly enabled ATI graphics")
        if session.resolve_console_transport() == "vnc" and (
            optical.vnc_port(vm_home) != port or not run_newworld.wait_for_socket(port, 20.0)
        ):
            raise siliconsheep.AcceptanceError("VM observation lost its isolated VNC identity")
        vnc = session.open_console_for_log(boot_log, legacy_port=port, vnc_factory=Vnc, wait_for_vnc=False)
        restart_result: dict[str, object] | None = None
        restart_powerdown = False
        shutdown_completed = False
        if args.qualify_pending_on_restart:
            ready_marker = text.find("[READY] desktop settled")
            ready_log_offset = text.find("\n", ready_marker)
            if ready_log_offset < 0:
                ready_log_offset = ready_marker + len("[READY] desktop settled")
            await_actionable_finder(
                vnc, ui, artifacts, proc, arm="before-restart", timeout=90.0,
                boot_log=boot_log, ready_log_offset=ready_log_offset)
            before_memory = open_memory_from_finder(
                vnc, ui, artifacts, proc, volume_name, label="before-restart")
            pending = require_pending_on_receipt(before_memory)
            evidence["pendingOnReceipt"] = pending
            (artifacts / "pending-on-receipt.json").write_text(
                json.dumps(pending, indent=2) + "\n")
            close_memory_to_finder(vnc, ui, proc)

            def restart_began() -> bool:
                return any(event.get("event") in ("restarted", "vm-samepid-restarted")
                           for event in siliconsheep.parse_events(reader.text()))

            run_newworld_restart._finder_restart(vnc, ui, confirm=restart_began)
            installer.await_restart(vm_home, proc, reader, None, 1, "Finder")
            restart_log = installer.wait_for_new_packaged_boot_log(
                vm_home, boot_log, proc, timeout=60.0, expected_generation=2)
            if restart_log is None:
                raise siliconsheep.AcceptanceError(
                    "VM qualification Restart did not publish post-restart boot log")
            restart_text, restart_ready = run_newworld.wait_for_text(
                restart_log, "[READY] desktop settled", args.ready_timeout, proc,
                expected_count=2)
            post_slice = installer.post_restart_slice(restart_text)
            if restart_ready is None or "[SYSV] osVersion=0x0922" not in post_slice:
                raise siliconsheep.AcceptanceError(
                    "VM qualification Restart did not return to 9.2.2 Finder")
            if session.resolve_console_transport() == "vnc" and (
                optical.vnc_port(vm_home) != port or not run_newworld.wait_for_socket(port, 20.0)
            ):
                raise siliconsheep.AcceptanceError(
                    "VM qualification Restart drifted from its VNC/VM owner")
            vnc.close(shutdown_reactor=False)
            vnc = session.open_console_for_log(restart_log, legacy_port=port, vnc_factory=Vnc, wait_for_vnc=False)
            recover_finder_desktop(vnc, ui, artifacts, proc, boot_log=restart_log)
            restart_marker = restart_text.rfind("[READY] desktop settled")
            restart_log_offset = restart_text.find("\n", restart_marker)
            if restart_log_offset < 0:
                restart_log_offset = restart_marker + len("[READY] desktop settled")
            await_actionable_finder(
                vnc, ui, artifacts, proc, arm="after-restart", timeout=90.0,
                boot_log=restart_log, ready_log_offset=restart_log_offset,
                close_restored_documents=True)
            after_memory = open_memory_from_finder(
                vnc, ui, artifacts, proc, volume_name, label="after-restart")
            after_state = memory_on_off_state(after_memory)
            evidence["postRestartPanelState"] = after_state
            (artifacts / "post-restart-memory-state.json").write_text(
                json.dumps(after_state, indent=2) + "\n")
            close_memory_to_finder(vnc, ui, proc)
            # The observer publishes after two live idle samples. Qualify the restart
            # while the guest is running, before asking it to shut down.
            segments = split_same_pid_generations(restart_log.read_text(errors="replace"))
            before_final = segments[0] if len(segments) >= 1 else ""
            after_final = segments[1] if len(segments) >= 2 else ""
            same_owner = identity_unchanged(identity)
            extfs_both = extfs_isolated(before_final) and extfs_isolated(after_final)

            def qualify_restart(powerdown: bool) -> dict[str, object]:
                return qualify_product_restart_transition(
                    before_final, after_final, reader.text(), vm_id=vm_id,
                    same_boot_log=restart_log.resolve() == boot_log.resolve(),
                    pending_on_authenticated=bool(pending["requestedOn"]),
                    identity_unchanged_across_restart=same_owner,
                    extfs_isolated_across_restart=extfs_both,
                    post_restart_shutdown_authenticated=powerdown,
                )

            restart_details = {
                "beforeBootLog": str(boot_log), "afterBootLog": str(restart_log),
                "postRestartPanelState": after_state,
            }
            restart_result = qualify_restart(False)
            evidence["restartQualification"] = {**restart_result, **restart_details}
            if restart_result["journeyPassed"] and proc.poll() is None:
                finder_shutdown(vnc, ui, proc, restart_log, vm_home,
                                verify_owner=lambda: verify_shutdown_owner(restart_log))
                final_segments = split_same_pid_generations(restart_log.read_text(errors="replace"))
                if len(final_segments) >= 2:
                    before_final, after_final = final_segments[:2]
                    extfs_both = extfs_isolated(before_final) and extfs_isolated(after_final)
                    restart_powerdown = POWERDOWN in after_final
                restart_result = qualify_restart(restart_powerdown)
                evidence["restartQualification"] = {**restart_result, **restart_details}
        elif args.localize_panel_spin:
            ready_marker = text.find("[READY] desktop settled")
            ready_log_offset = text.find("\n", ready_marker)
            if ready_log_offset < 0:
                ready_log_offset = ready_marker + len("[READY] desktop settled")
            action = localize_panel_spin(
                vnc, ui, artifacts, proc, volume_name,
                arm=args.localize_panel_spin, dwell_seconds=args.panel_spin_dwell,
                panel_open_timeout=args.panel_open_timeout,
                finder_stabilize_timeout=args.finder_stabilize_timeout,
                boot_log=boot_log, ready_log_offset=ready_log_offset)
            action["provenance"] = {
                "identity": identity, "overlays": overlays,
                "bootLog": str(boot_log), "opticalAttached": False,
            }
            evidence["panelSpinLocalization"] = action
            action_path = artifacts / f"panel-spin-{args.localize_panel_spin}.json"
            action_path.write_text(json.dumps(action, indent=2) + "\n")
        else:
            evidence["memoryPanel"] = observe_memory_panel(
                vnc, ui, artifacts, proc, volume_name)
        if not args.qualify_pending_on_restart:
            live_text = boot_log.read_text(errors="replace")
            terminal = parse_file_mapping_terminal(live_text)
            evidence["gestalt"] = terminal
            identity_ok = identity_unchanged(identity)
            evidence["preShutdownIdentityUnchanged"] = identity_ok
            # The default observation makes raw panel capture optional. Localization,
            # in contrast, must finish its selected control or treatment arm.
            journey_passed = (
                terminal["status"] == "PASS"
                and identity_ok
                and extfs_isolated(live_text)
                and (not args.localize_panel_spin
                     or evidence["panelSpinLocalization"]["status"] == "PASS")
            )
            try:
                if journey_passed and proc.poll() is None:
                    finder_shutdown(vnc, ui, proc, boot_log, vm_home,
                                    verify_owner=lambda: verify_shutdown_owner(boot_log))
                    shutdown_completed = True
            except siliconsheep.AcceptanceError as exc:
                evidence["shutdownFailureReason"] = str(exc)
                if not args.localize_panel_spin:
                    raise
        final_text = boot_log.read_text(errors="replace")
        extfs_stayed_isolated = extfs_isolated(final_text)
        terminal = (restart_result["after"] if restart_result is not None
                    else parse_file_mapping_terminal(final_text))
        evidence["gestalt"] = terminal
        evidence["lifecycle"] = {
            "finder922": True,
            "authenticPowerDown": (
                restart_powerdown
                or (shutdown_completed and POWERDOWN in final_text)),
            "identityUnchanged": identity_unchanged(identity),
            "sourceUnchanged": (source.stat().st_size == source_size
                                and imported.sha256(source) == source_sha),
            "extfsIsolated": extfs_stayed_isolated,
            "bootLog": str(boot_log),
        }
        lifecycle = evidence["lifecycle"]
        passed = (
            terminal["status"] == "PASS"
            and (not args.qualify_pending_on_restart
                 or restart_result is not None and restart_result["status"] == "PASS")
            and (not args.localize_panel_spin
                 or evidence["panelSpinLocalization"]["status"] == "PASS")
            and "shutdownFailureReason" not in evidence
            and lifecycle["authenticPowerDown"]
            and lifecycle["identityUnchanged"]
            and lifecycle["sourceUnchanged"]
            and lifecycle["extfsIsolated"]
        )
        evidence["verdict"] = "PASS" if passed else "INCONCLUSIVE"
    except Exception as exc:
        evidence["error"] = str(exc)
        raise
    finally:
        if vnc is not None:
            try:
                vnc.close(shutdown_reactor=False)
            except Exception as exc:
                evidence["vncCloseError"] = str(exc)
        if proc is not None:
            try:
                if boot_log is not None and proc.poll() is None:
                    evidence["diagnosticStop"] = diagnostic_stop_for_profile(
                        vm_home, proc, boot_log, group=proc.pid)
            finally:
                try:
                    proc.close()
                except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
                    evidence["launchCustodyError"] = str(exc)
                    evidence["verdict"] = "INCONCLUSIVE"
                evidence["launchGroupSettled"] = proc.closed
        if boot_log is not None:
            try:
                evidence["bootLogReceipts"] = fast_path.receipts(
                    boot_log.read_text(errors="replace"), runner="newworld-virtual-memory")
            except OSError as exc:
                evidence["bootLogReadError"] = str(exc)
        try:
            evidence_path.write_text(json.dumps(evidence, indent=2) + "\n")
        except OSError as exc:
            if "error" not in evidence:
                raise
            print(f"WARNING: could not retain VM observation evidence: {exc}",
                  file=sys.stderr, flush=True)
    print(f"{evidence['verdict']}: Virtual Memory observation; evidence={evidence_path}")
    return 0 if evidence["verdict"] == "PASS" else 4


session.install_shim_module(__name__, hilite, frozenset({"_finder_shutdown_select"}))


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    finally:
        vnc_driver.shutdown()
