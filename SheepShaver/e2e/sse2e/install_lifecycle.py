"""Stage module extracted from run_native_atapi_install.py (#98 5C / #156)."""
from __future__ import annotations

import hashlib
import json
import math
import os
import re
import signal
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from contextlib import ExitStack
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, BinaryIO, Callable

from PIL import Image, ImageChops, ImageStat

from sse2e import (
    fast_path,
    guest_software_update,
    install_ownership,
    install_patch_receipt,
    install_stall,
    jit_native_map,
    native_nvram,
    newworld,
    session,
    shutdown_wait,
    uidump,
)
from sse2e import modal_alert as uidump_modal_alert
from sse2e.console_frame import RpcConsole
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e.session import powerdown_ack_count, reset_ack_count
from sse2e.vnc import Vnc


from sse2e.install_evidence import (
    HERE, HOST_LEASE, INSTALLER_BOOT_TIMEOUT, INSTALLER_COPY_DEADLINE_ERROR,
    INSTALLER_ROMS, NATIVE_PREFS, REPO, SHEEP, SHEEPSHAVER, SLOT_BOOT,
    SNAPSHOT_TIMEOUT, SYSV_WAIT_TIMEOUT, _n,
    installer_copy_failure_outcome, write_installer_copy_stage_result, installer_copy_generation, LifecycleObservations, INSTALLER_RUNDIR_RECORDS, INSTALLER_RUN_EVIDENCE, installer_lease_emulator, open_installer_record, InstallerBootLogPin, installer_ata_ring_receipt, retain_installer_run_evidence, bind_installer_ata_ring, remember_installer_launch, installer_patch_failure, retain_pending_installer_evidence, run_installer_copy_stage, JourneyError, JourneyInconclusive, InstallerLeaseRefusal, JourneyUnmeasured, UNMEASURED_EXIT, REFUSAL_FILE_ENV, REFUSAL_NONCE_ENV, LOAD_REFUSAL_STATE, write_unmeasured_refusal, GuestRelease, GUEST_RELEASES, guest_release, native_install_witness, resolve_native_install_arm, installer_launch_config, validate_source_iso, SHADOW_SUMMARY_RE, MMIO_SITE_SUMMARY_RE, MMIO_SITE_EA_RE, MMIO_SITE_DIRECT_SUMMARY_RE, parse_invalidation_shadow_summary, parse_mmio_site_census, parse_mmio_site_direct, sha256, authenticate_921_drive_selection, authenticate_921_source_control, fresh_work_dir, immutable_file_identity, immutable_file_snapshot, clone_prepared_target, validate_no_target_control_receipt, validate_after_select_receipt, validate_after_info_receipt, recent_modal_app_event, classify_post_info_sample, advance_post_info_convergence, validate_license_decision_receipt, parse_usb_button_transitions, EXACT_ZERO_ACTION_USB, write_owned_usb_baseline, produce_license_decision_usb_evidence, validate_owned_usb_baseline, validate_single_usb_button_transition, held_decision_failure_reason, retained_sample_truth, held_frame_crops, has_installer_menu, bind_held_frame, exact_921_welcome, validate_held_disagree_control, own_control_bundle, recheck_owned_control_bundle,
)

def stopped_target_evidence(target: Path) -> tuple[dict[str, object], dict[str, object]]:
    """Authenticate the installed Memory CDEV from the stopped raw HFS+ catalog.

    Finder UI and a successful SYSV boot do not prove which Control Panels were
    installed.  Reuse the VM-off endpoint producer because it validates the APM,
    primary header plus repair-header geometry, the complete catalog, and the
    primary Finder blessing before it exposes paths.  Absence or a primary
    clean-unmount bit of zero is evidence of an unmet prerequisite, never PASS.
    """
    tools = SHEEPSHAVER / "tools"
    if str(tools) not in sys.path:
        sys.path.insert(0, str(tools))
    import ns_hfs_vm_off_delta as hfs_delta

    endpoint = hfs_delta.produce_raw_endpoint(target)
    try:
        memories = [item for item in endpoint["catalogInventory"]
                    if item["type"] == "file" and
                    item["path"] == "/System Folder/Control Panels/Memory"]
        if len(memories) != 1:
            prerequisite = {
                "status": "INCONCLUSIVE",
                "reason": "stopped HFS+ catalog lacks one exact blessed-system Memory control panel",
                "exactPath": "/System Folder/Control Panels/Memory",
                "matches": len(memories),
            }
        else:
            memory = memories[0]
            resource = memory["resourceFork"]
            complete_resource = (resource["size"] > 0 and
                                 resource["extentCoverage"] == "full")
            prerequisite = ({
                "status": "PASS",
                "basis": "read-only stopped raw-image APM/HFS+ catalog and Finder blessing",
                "exactPath": memory["path"],
                "cnid": memory["cnid"],
                "parentCNID": memory["parentCNID"],
                "dataFork": memory["dataFork"],
                "resourceFork": resource,
            } if complete_resource else {
                "status": "INCONCLUSIVE",
                "reason": "Memory control panel resource fork is empty or not fully covered",
                "exactPath": memory["path"],
                "resourceFork": resource,
            })
        clean_unmounted = endpoint["cleanUnmounted"] is True
        if prerequisite["status"] == "PASS" and not clean_unmounted:
            prerequisite = {
                "status": "INCONCLUSIVE",
                "reason": "primary HFS+ volume header does not report a clean unmount",
                "exactPath": prerequisite["exactPath"],
                "cleanUnmounted": False,
            }
        target_receipt = {
            "contentIdentity": endpoint["identity"],
            "layout": endpoint["layout"],
            "volume": endpoint["volume"],
            "volumeHeaders": endpoint["volumeHeaders"],
            "cleanUnmounted": clean_unmounted,
            "unmountedBitSet": endpoint["unmountedBitSet"],
            "bootVolumeInconsistent": endpoint["bootVolumeInconsistent"],
            "cleanUnmountReasons": endpoint["cleanUnmountReasons"],
            "cleanUnmountStatus": ({
                "status": "PASS",
                "basis": "primary HFS+ unmounted bit set and boot-inconsistent bit clear"
            } if clean_unmounted else {
                "status": "INCONCLUSIVE",
                "reason": "primary HFS+ clean-unmount flags do not authenticate a clean stop",
            }),
            # Lifecycle bits are useful negative evidence, but they are not a filesystem checker.
            "filesystemConsistency": {
                "status": "INCONCLUSIVE",
                "reason": "HFS+ lifecycle flags alone do not verify filesystem consistency",
            },
            "wrapperHeaders": endpoint["wrapperHeaders"],
            "catalogState": endpoint["catalogState"],
            "allocationState": endpoint["allocationState"],
        }
        return target_receipt, prerequisite
    finally:
        endpoint["_reader"].close()


def stopped_lifecycle_verdict(guest_release: str, prerequisite_status: str,
                              clean_unmounted: bool) -> str:
    """Keep lifecycle acceptance fail-closed when the primary VH is still dirty."""
    return ("PASS" if clean_unmounted and
            (guest_release != "921" or prerequisite_status == "PASS") else "INCONCLUSIVE")


def authenticate_stopped_shutdown(proc: subprocess.Popen[str], boot_log: Path,
                                  label: str, *, iso_free: bool = True,
                                  require_dump: bool = True,
                                  product_boot: bool = False) -> dict[str, int]:
    exit_code = proc.poll()
    if exit_code is None:
        raise JourneyError(f"{label} process is still running at stopped-disk inspection")
    if exit_code != 0:
        raise JourneyError(f"{label} process exited {exit_code} at stopped-disk inspection")
    text = boot_log.read_text(errors="replace")
    if powerdown_ack_count(text) < 1:
        raise JourneyError(f"{label} lacks authentic POWERDOWN acknowledgement")
    # NS_TERM_DUMP gates this sentinel; normal packaged POWERDOWN does not emit it.
    # Keep it mandatory for dump-armed/direct boots, but use the guest Cuda receipt
    # and supervisor exit for normal packaged stops. Neither proves a clean disk:
    # stopped_target_evidence still checks the primary HFS+ unmount flags below.
    if require_dump and "[DUMP-DONE]" not in text:
        raise JourneyError(f"{label} lacks stopped-state DUMP-DONE evidence")
    if iso_free:
        assert_iso_free_atapi(text, label, require_summary=True,
                              product_boot=product_boot)
        return {"present": 0, "blocks_read": 0, "berr": 0}
    summaries = [line for line in text.splitlines()
                 if line.startswith("[ATAPI-SHARED] reads=")]
    if len(summaries) != 1:
        raise JourneyError(f"{label} did not publish one final ATAPI summary")
    facts = {}
    for key in ("packet", "read10", "read12", "blocks_read", "present", "berr"):
        match = re.search(rf"(?:^| ){key}=(\d+)(?: |$)", summaries[0])
        if match is None:
            raise JourneyError(f"{label} ATAPI summary lacks numeric {key}")
        facts[key] = int(match.group(1))
    if (facts["present"] != 1 or facts["berr"] != 0 or
            facts["packet"] == 0 or facts["blocks_read"] == 0 or
            facts["read10"] + facts["read12"] == 0):
        raise JourneyError(f"{label} lacks positive error-free optical read evidence: {facts}")
    return facts


RECOVERY_SENTINEL = b"NS_RECOVERY_STATE_B_494\x00"


def recovery_sentinel(disk: Path, *, add: bool) -> bool:
    """Mutate a bounded Apple_Free block so whole-disk recovery has an exact state-B observable."""
    inspected = _n().subprocess.run(
        [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(disk)],
        cwd=REPO, text=True, capture_output=True,
    )
    if inspected.returncode != 0:
        raise JourneyError((inspected.stderr or inspected.stdout).strip())
    free = [
        (int(match.group(1)), int(match.group(2)))
        for line in inspected.stdout.splitlines()
        if (match := re.match(r"^\s*\d+\s+Apple_Free\s+(\d+)\s+(\d+)\s+", line))
    ]
    if not free or free[-1][1] < 1:
        raise JourneyError("installed target has no bounded Apple_Free block for recovery sentinel")
    offset = free[-1][0] * 512
    mode = "r+b" if add else "rb"
    with disk.open(mode) as image:
        image.seek(offset)
        present = image.read(len(RECOVERY_SENTINEL)) == RECOVERY_SENTINEL
        if add and not present:
            image.seek(offset)
            image.write(RECOVERY_SENTINEL)
            image.flush()
            os.fsync(image.fileno())
            present = True
    return present


def resolve(name: str) -> Path:
    result = _n().subprocess.run(
        [str(SHEEP), "resolve", name], cwd=REPO, text=True, capture_output=True,
    )
    if result.returncode != 0 or not result.stdout.strip():
        raise JourneyError((result.stderr or result.stdout).strip())
    return Path(result.stdout.strip()).resolve()


def create_packaged_request(path: Path, iso: Path) -> None:
    # Native separate storage reads systemDiskGib; the legacy targetDiskSizeGb is
    # ignored. Explicit intent keeps this 2 GiB fixture off the product's 4 GiB default.
    system_disk_gib = 2
    path.write_text(json.dumps({
        "name": "Mac OS 9.2.2 Native Packaged Acceptance",
        "romPath": "", "ramMb": 256, "osTarget": "macos922",
        "machineTarget": "newworld", "diskMode": "existing", "diskSizeGb": 0,
        "diskPath": str(iso), "cdPath": "", "screen": "win/640/480",
        "targetDiskMode": "create", "systemDiskGib": system_disk_gib, "targetDiskPath": "",
        "sheepssl": "off",
    }, indent=2) + "\n")
    # This is request intent, not an observation of the disk the backend creates.
    print(f"PACKAGED-REQUEST: systemDiskGib={system_disk_gib} "
          f"expectedSystemDiskBytes={system_disk_gib * 1024 ** 3}", flush=True)


def launch(*, profile: str, label: str, env: dict[str, str], expect: str,
           timeout: int = INSTALLER_BOOT_TIMEOUT,
           prefs: Path = NATIVE_PREFS) -> tuple[subprocess.Popen[str], Any, Path]:
    command = [
        str(SLOT_BOOT), "--profile", profile, "--prefs", str(prefs),
        "--label", label, "--timeout", str(timeout), "--expect", expect,
    ]
    launch_env = dict(env)
    _n().session.apply_console_transport_env(launch_env)
    for key, value in launch_env.items():
        command.extend(("--setenv", f"{key}={value}"))
    for overlay in (_n().NATIVE.env if _n().NATIVE else ()):
        command.extend(("--setenv", overlay))
    if _n().NATIVE and _n().NATIVE.trailing:
        # ss-slot-boot passes everything after `--` to the emulator and keeps the lock FD.
        command.extend(("--", *_n().NATIVE.trailing))
    command = mark_test_boot(command)
    proc = _n().subprocess.Popen(
        command, cwd=REPO, stdout=_n().subprocess.PIPE, stderr=_n().subprocess.STDOUT,
        text=True, bufsize=1, pass_fds=_n().NATIVE.pass_fds if _n().NATIVE else (),
    )
    _n().ACTIVE.append(proc)
    reader = _n().run_newworld.OutputReader(proc)
    log = _n().run_newworld.wait_for_launch(reader, proc, 45.0)
    if log is None:
        raise JourneyError(f"{label} did not publish an authoritative boot log")
    return proc, reader, log


def launch_product_target(target: Path, label: str, ui_dir: Path, *,
                          timeout: int = 300) -> tuple[subprocess.Popen[str],
                                                       Any, Path]:
    """Boot the installed target exactly as `make e2e-installed-target` does (#2642).

    WHY: the installer profile does not apply the product VM policy, so a freshly
    installed 9.2.2 disk booted there lands in the #1897 failed-VM state ("not enough
    Virtual Memory ... Extensions have been disabled") and its timings mean nothing. Reusing
    run_installed_target_check's command keeps `sheep boot --system` and its policy in one
    place. Unlike that check this boots `target` itself, not a clone: the journey inspects
    the stopped disk afterwards. Headless (no --gui).
    """
    profile = _n().product_target.selected_profile(target)
    if profile is None:
        raise JourneyError("`sheep boot --system` selected no profile for the installed target")
    command = _n().product_target.product_boot_command(target, profile, label, timeout, ui_dir)
    console_env: dict[str, str] = {}
    _n().session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        command += ["--env", f"{k}={v}"]
    for overlay in (_n().NATIVE.env if _n().NATIVE else ()):
        command += ["--env", overlay]
    if _n().NATIVE and _n().NATIVE.trailing:
        command += ["--", "--", *_n().NATIVE.trailing]
    command = mark_test_boot(command)
    proc = _n().subprocess.Popen(command, cwd=REPO, stdout=_n().subprocess.PIPE,
                            stderr=_n().subprocess.STDOUT, text=True, bufsize=1,
                            pass_fds=_n().NATIVE.pass_fds if _n().NATIVE else ())
    _n().ACTIVE.append(proc)
    reader = _n().run_newworld.OutputReader(proc)
    log = _n().run_newworld.wait_for_launch(reader, proc, 900.0)  # includes host-lease queueing
    if log is None:
        raise JourneyError(f"{label} did not publish an authoritative boot log")
    return proc, reader, log


def bind_product_target(proc: subprocess.Popen[str], boot_log: Path, *,
                        invocation_start: int, expected_binary: Path,
                        label: str) -> session.LifecycleLeaseGuard:
    """Pin the product launch before interacting with the installed target."""
    try:
        identity = session.wait_for_lifecycle_lease(
            proc, invocation_start=invocation_start, expected_binary=expected_binary,
            expected_label=label, timeout=45.0)
        if boot_log.resolve(strict=True) != identity.run_dir.resolve(strict=True) / "boot.log":
            raise JourneyInconclusive("installed target log differs from leased run")
    except (OSError, session.LifecycleLeaseError) as exc:
        raise JourneyInconclusive(f"installed target lease unavailable: {exc}") from exc
    return session.LifecycleLeaseGuard(identity, proc.pid, invocation_start, expected_binary, label)


def assert_product_vm_policy(text: str, ui_dir: Path) -> None:
    """FAIL the journey on the failed-VM state, naming it (#1897), not a generic boot error.

    Established: the `[VM-STATE]` receipts agree with the published policy (#3451: the product
    default here is guest-controlled with VM started, hybrid with a decline elsewhere;
    sse2e/vm_policy.py), and the UIDUMP front window is not a modal alert (the failed-VM
    notice is one). Not established: a clean `$AF0` (the final
    shutdown block does that) or any workload.
    """
    reasons = _n().product_target.vm_policy_failures(text)
    try:
        modal = _n().uidump_modal_alert.detect_live(ui_dir, timeout=10.0)
    except Exception as exc:  # no snapshot means the alert check is unmeasured: fail closed
        raise JourneyError(f"installed target UIDUMP snapshot unavailable: {exc!r}") from exc
    if modal.awaiting_input:
        reasons.append(f"modal alert on screen: {modal.title!r} {modal.text!r}"
                       " (the #1897 failed-VM alert reads 'not enough Virtual Memory')")
    if reasons:
        raise JourneyError("installed target boot is not a product VM-policy state: "
                           + "; ".join(reasons))


def vnc_port(log: Path) -> int:
    prefs = log.parent / "prefs"
    deadline = _n().time.monotonic() + 10.0
    while _n().time.monotonic() < deadline:
        if prefs.exists():
            for line in prefs.read_text(errors="replace").splitlines():
                if line.startswith("vncport "):
                    return int(line.split()[1])
        _n().time.sleep(0.1)
    raise JourneyError("slot prefs did not publish a VNC port")


def unique_rpc_socket(text: str, what: str) -> Path:
    """The one C2.0 RPC endpoint this exact run's log announced (#29); see
    `run_siliconsheep_install.packaged_rpc_socket`. A missing or repeated announcement is UNMEASURED."""
    path = _n().installer.packaged_rpc_socket(text)
    if path is None:
        raise JourneyUnmeasured(f"{what} log has no unique RPC listener")
    return path


def open_guest_console(endpoint: int | Path) -> Vnc | RpcConsole:
    """A VNC client for a direct slot boot, or an RPC/SHM console for a packaged launch (#29).

    The packaged launch names this process as the engine's console owner
    (`--console-owner-pid`), which is what lets these RPCs through; `RpcConsole` exposes the
    same click/capture/key calls as `Vnc`, so the install flow is unchanged.
    """
    if isinstance(endpoint, Path):
        return _n().installer.packaged_console(endpoint)
    return _n().Vnc(port=endpoint)


def raw_pointer(console: Vnc | RpcConsole, x: int, y: int) -> None:
    """Move the pointer to guest coordinates without canvas scaling, on either console."""
    if isinstance(console, RpcConsole):
        console._rpc.input_pointer(x, y)
    else:
        console._client.mouseMove(x, y)


def raw_press(console: Vnc | RpcConsole) -> None:
    """Press and release the primary button where the pointer is, on either console."""
    if isinstance(console, RpcConsole):
        console._rpc.input_button(0, 1)
        console._rpc.input_button(0, 0)
    else:
        console._client.mousePress(1)


# The direct slot-boot shutdown bound before #2502; it stays the base of the progress wait.
SLOT_SHUTDOWN_BASE_S = 120.0


class StopTimeout(JourneyError):
    """A direct slot boot's authentic Shut Down that outlived its progress-aware bound."""

    def __init__(self, message: str, wait: shutdown_wait.WaitResult) -> None:
        super().__init__(message)
        self.wait = wait
        self.capture = None


def wait_for_installer_endpoint(
    boot_log: Path, proc: subprocess.Popen[str], guest: GuestRelease, *,
    boot_log_pin: InstallerBootLogPin | None = None, installer_pid=None,
    rpc_console: bool = False,
) -> tuple[int | Path, float]:
    """Wait for the installer and confirm which endpoint belongs to its launch.

    Returns the VNC port for a direct slot boot, or the RPC socket for a packaged launch
    (`rpc_console`, #29), whose SDL3 Console opens no VNC listener.
    """

    marker = f"[SYSV] osVersion=0x{guest.sysv}"
    options = {"read_log": boot_log_pin.read_text} if boot_log_pin else {}
    def pinned_listener(text: str) -> int:
        # The emulator's listening message comes from the pinned log. Prefs
        # and convenience links can name a different slot or generation.
        ports = set(re.findall(
            r"Listening for VNC connections on TCP port ([0-9]{1,5})$", text, re.MULTILINE))
        if len(ports) != 1 or not 0 < (port := int(ports.pop())) <= 65535:
            raise JourneyUnmeasured("installer ATA access-ring log has no unique VNC listener")
        return port

    try:
        text, sysv = _n().run_newworld.wait_for_text(
            boot_log, marker, _n().SYSV_WAIT_TIMEOUT, proc, **options)
        if sysv is None:
            raise JourneyError(f"native installer did not reach {guest.name}")
        if rpc_console:
            socket_path = unique_rpc_socket(text, "native installer")
            # Same refusal as the VNC arm: a changed listener or a lost log means the console
            # would not belong to this launch.
            if boot_log_pin is not None and unique_rpc_socket(
                    boot_log_pin.read_text(), "installer ATA access-ring") != socket_path:
                raise JourneyUnmeasured("installer ATA access-ring RPC listener changed")
            if installer_pid is not None:
                installer_pid()
            return socket_path, sysv
        port = pinned_listener(text) if boot_log_pin else _n().vnc_port(boot_log)
        ready = _n().run_newworld.wait_for_socket(port, 20.0)
        # Refuse a changed listener or a lost log before opening a guest input channel.
        if boot_log_pin is not None and pinned_listener(boot_log_pin.read_text()) != port:
            raise JourneyUnmeasured("installer ATA access-ring VNC listener changed")
    except OSError as exc:
        if boot_log_pin is None:
            raise
        boot_log_pin.identity = None
        raise JourneyUnmeasured(f"installer ATA access-ring launch log unavailable: {exc}") from exc
    if not ready:
        raise JourneyError("native installer did not expose its VNC endpoint")
    if installer_pid is not None:
        installer_pid()
    return port, sysv


def stop(proc: subprocess.Popen[str], *, allow_verdict_failure: bool = False,
         boot_log: Path | None = None,
         product_guard: session.LifecycleLeaseGuard | None = None) -> shutdown_wait.WaitResult:
    """Request power-off and wait for the guest's own Shut Down (#2502 progress wait).

    Without `boot_log` there is no in-band progress to read, so the wait is the fixed base
    bound exactly as before. A timeout raises StopTimeout (a JourneyError) carrying the wait
    record; its UNMEASURED verdict is honoured only by callers that check it.
    """
    tail = shutdown_wait.LogTail(boot_log) if boot_log is not None else None
    if proc.poll() is None:
        if product_guard is None:
            proc.send_signal(signal.SIGUSR1)
        else:
            # The product relay is sheep, which exits on SIGUSR1. Signal
            # only its original leased emulator, still waiting on the relay.
            if product_guard.invocation_pid != proc.pid:
                raise JourneyInconclusive("installed target lease belongs to another launcher")
            try:
                product_guard.action(
                    lambda: os.kill(product_guard.identity.emulator_pid, signal.SIGUSR1),
                    allow_clean_exit=True)
            except (OSError, session.LifecycleLeaseError) as exc:
                raise JourneyInconclusive(f"installed target shutdown lease refused: {exc}") from exc
    result = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(proc), read_log=tail.read if tail else None,
        policy=shutdown_wait.WaitPolicy.for_base(SLOT_SHUTDOWN_BASE_S))
    if result.timed_out:
        raise StopTimeout(result.error_text(), result)
    if result.exit_code != 0 and not allow_verdict_failure:
        raise JourneyError(f"slot boot exited {result.exit_code}; see its authoritative boot log")
    return result


_HOST_POWER_REQUEST = re.compile(r"^\[BOOT\] host (shutdown|restart) requested")
_POWER_RECEIPT = re.compile(r"^\[POWER-RECEIPT\] when=(\S+) .*?\bverdict=(\S+)")
_GCLK_NAP = re.compile(r"^\[GCLK\] guest_s=([0-9.]+) .*?\bnap_s=([0-9.]+)")


def classify_host_power_sequence(text: str) -> dict[str, object]:
    """Name where the emulator's host Power-key sequence stopped in one boot log (#2502).

    Every marker below is printed unconditionally by e2e_check_host_shutdown()
    (emul_op.cpp) or the Cuda power handler (main_unix.cpp); none needs a diagnostic flag.
    That state machine advances only on guest SynchIdleTime calls, so the stage at which
    the markers stop says how far the guest's own idle loop carried it:

    - ``request-unconsumed``: no request line; the idle hook never consumed the signal.
    - ``power-key-held``: key down but no key up; the guest made fewer than four idle
      calls after the press, so the emulator never released the key.
    - ``no-dialog-after-key-up``: the key was released but no modal candidate appeared.
    - ``dialog-not-ready``: a modal candidate appeared but no action control was ready.
    - ``confirmed-no-ack``: the action key was sent but the guest never powered down/reset.
    - ``acknowledged``: the guest's own PowerDown/Reset reached Cuda.
    - ``microbug-nmi``: not acknowledged, and an emulator ``[POWER-RECEIPT]`` after the
      request read the ROM NMI latch ($C2C bit 7), the SysError flag ($BFF bit 7) and no
      installed debugger (MacJmp == 0): the press became a Command-Power programmer's
      interrupt and the guest sits at the ROM MicroBug prompt (#2502). It takes precedence
      over the marker-based names below ``acknowledged`` because it explains them.

    Plain terms: two boundaries of the golden install stage stalled at different places
    (10-17 after key up with a busy guest, 10-18 before key up with a napping guest), and
    the bare timeout text could not tell them apart or even say which boot stalled.

    This is a reading of the boot log, not of the guest. It does not establish whether
    a dialog or a system-error alert is on screen (read DSErrCode for that) or why the
    guest stopped idling. Heartbeat and nap figures are copied for a reader, not scored.
    """
    lines = text.splitlines()
    requests = [i for i, line in enumerate(lines) if _HOST_POWER_REQUEST.match(line)]
    if not requests:
        return {"signature": "request-unconsumed", "requestKind": None}
    start = requests[-1]
    kind = _HOST_POWER_REQUEST.match(lines[start]).group(1)
    tail = lines[start:]

    def first(*markers: str) -> int | None:
        for offset, line in enumerate(tail):
            if line.startswith(markers):
                return start + offset + 1
        return None

    markers = {
        "request": start + 1,
        "keyUp": first("[BOOT] Power key up"),
        "modalCandidate": first("[BOOT] modal candidate"),
        "actionReady": first("[BOOT] action control ready"),
        "confirmSent": first("[BOOT] confirming stable Shut Down"),
        "dialogCleared": first("[BOOT] dialog cleared"),
        "acknowledged": first(*(_n().session.POWERDOWN_ACK_MARKERS
                                if kind == "shutdown" else
                                _n().session.RESET_ACK_MARKERS)),
    }
    # #2502: the emulator's own receipts for this request (request + heartbeat lines). A
    # missing receipt is UNPRINTED (older binary, NS_JIT_NO_HEARTBEAT, interpreter), not
    # evidence against MicroBug; only a printed microbug-nmi verdict selects that name.
    receipts = [line for line in tail if _POWER_RECEIPT.match(line)]
    microbug = any(_POWER_RECEIPT.match(line).group(2) == "microbug-nmi" for line in receipts)
    if markers["acknowledged"] is not None:
        signature = "acknowledged"
    elif microbug:
        signature = "microbug-nmi"
    elif markers["confirmSent"] is not None:
        signature = "confirmed-no-ack"
    elif markers["modalCandidate"] is not None:
        signature = "dialog-not-ready"
    elif markers["keyUp"] is not None:
        signature = "no-dialog-after-key-up"
    else:
        signature = "power-key-held"
    # MSR[POW] nap seconds before and after the request: growth means the NanoKernel had
    # nothing to run (a blocked guest), no growth with a high block rate means a busy one.
    naps = [(float(m.group(1)), float(m.group(2)))
            for m in (_GCLK_NAP.match(line) for line in tail) if m]
    before = [(float(m.group(1)), float(m.group(2)))
              for m in (_GCLK_NAP.match(line) for line in lines[:start]) if m]
    return {
        "signature": signature,
        "requestKind": kind,
        "markerLines": markers,
        "powerReceipts": [line[:400] for line in receipts][:6],
        "foreignSettleSamples": sum("sample from another process context ignored" in line
                                    for line in tail),
        "appLinesAfterRequest": [line for line in tail if line.startswith("[APP] ")][:8],
        "heartbeatsAfterRequest": [line[:200] for line in tail if line.startswith("[HB ")][:6],
        "dsErrLiveAfterRequest": [line for line in tail
                                  if line.startswith("[UI-AUTH] AF0-LIVE")][:8],
        "napSecondsAtLastGclkBeforeRequest": before[-1] if before else None,
        "napSecondsAfterRequest": naps[:6],
    }


def power_signature_suffix(boot_log: Path, *,
                           boot_log_pin: InstallerBootLogPin | None = None) -> str:
    """Name a MicroBug NMI in the failure text itself (#2502), and nothing else.

    The receipt JSON carries every signature; only ``microbug-nmi`` is surfaced in the error
    line because it changes what a reader should do next (a stuck modifier, not a guest
    stall). Acceptance is unchanged: the boundary still fails.
    """
    try:
        text = boot_log_pin.read_text() if boot_log_pin else boot_log.read_text(errors="replace")
        if classify_host_power_sequence(text)["signature"] == "microbug-nmi":
            return " (power-sequence signature: microbug-nmi)"
    except Exception:
        # The signature is supplementary. A failed diagnostic must not replace
        # the shutdown error it was asked to annotate.
        pass
    return ""


def stop_installer_after_copy(
    artifacts: Path, boot_log: Path, proc: subprocess.Popen[str], *,
    vm_home: Path | None, packaged: bool, installer_pid=None,
    ata_access_ring_limit: int | None = None,
    ata_ring_lease: Any = None,
    boot_log_pin: InstallerBootLogPin | None = None,
) -> Path:
    """Stop the installer and return the log qualified for copy-only postchecks."""
    requested_utc = datetime.now(timezone.utc).isoformat(timespec="seconds")
    shutdown_error = None
    shutdown_wait_record = None
    shutdown_capture = None
    try:
        if packaged:
            result = _n().installer.stop_authentically(
                vm_home, proc, boot_log=boot_log, capture=True, owned_pid=installer_pid,
                read_boot_log=boot_log_pin.read_available if boot_log_pin else None)
        else:
            result = stop(proc, boot_log=boot_log)
        shutdown_wait_record = result.to_dict()
    except BaseException as exc:
        shutdown_error = exc
        if isinstance(exc, JourneyUnmeasured) or not isinstance(
                exc, (_n().installer.siliconsheep.AcceptanceError, JourneyError)):
            raise
        timeout = getattr(exc, "wait", None)
        if timeout is not None:
            shutdown_wait_record = timeout.to_dict()
            shutdown_capture = getattr(exc, "capture", None)
        message = (f"installer copy completed and Quit returned to Finder, but guest "
                   f"shutdown failed: {exc}{power_signature_suffix(boot_log, boot_log_pin=boot_log_pin)}")
        if timeout is not None and timeout.unmeasured:
            raise JourneyUnmeasured(message) from exc
        raise JourneyError(message) from exc
    finally:
        # The copy and shutdown are separate boundaries. Preserve the original
        # shutdown exception even if an independent evidence collection step fails.
        shutdown_passed = shutdown_error is None and shutdown_wait_record is not None
        run_evidence = None
        retention_error = None
        try:
            run_evidence = _n().retain_installer_run_evidence(
                artifacts, boot_log, proc,
                outcome=("installer-shutdown-passed" if shutdown_passed
                         else "installer-shutdown-failed"),
                stop_emulator=shutdown_capture is None and not shutdown_passed,
                error=shutdown_error, owned_pid=installer_pid,
                ata_access_ring_limit=ata_access_ring_limit, ata_ring_lease=ata_ring_lease,
                boot_log_pin=boot_log_pin)
            _n().PENDING_INSTALLER_EVIDENCE = None
            if boot_log_pin is not None:
                boot_log_pin.close()
        except Exception as exc:
            retention_error = str(exc)
            print(f"installer run evidence unavailable: {exc}", file=sys.stderr)
        kept = run_evidence["kept"] if run_evidence is not None else {}
        shutdown_log = None
        shutdown_log_error = None
        kept_log = artifacts / "installer-boot.log"
        try:
            if boot_log_pin is None:
                shutdown_log = boot_log.read_text(errors="replace")
            elif "installer-boot.log" in kept:
                with open_installer_record(kept_log) as stream:
                    shutdown_log = stream.read().decode("utf-8", errors="replace")
            else:
                missing = run_evidence["missing"] if run_evidence is not None else []
                reason = next((row["reason"] for row in missing
                               if row["source"] == str(boot_log)), "owned boot log not retained")
                raise OSError(reason)
        except OSError as exc:
            shutdown_log_error = str(exc)
        power_sequence = None
        power_sequence_error = None
        if shutdown_log is not None:
            try:
                power_sequence = _n().classify_host_power_sequence(shutdown_log)
            except Exception as exc:
                power_sequence_error = str(exc)
        try:
            shutdown_receipt = {
                "schema": "native-installer-shutdown/1",
                "copyCompleted": True,
                "quitReturnedToFinder": True,
                "requestedUtc": requested_utc,
                "observedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                "supervisorExitCode": proc.poll(),
                "hostSigsegv": None if shutdown_log is None else "SIGSEGV\n" in shutdown_log,
                "authenticPowerdown": (None if shutdown_log is None else
                                      powerdown_ack_count(shutdown_log) > 0),
                "dumpDone": (None if shutdown_log is None else
                             "[DUMP-DONE] atexit dumps complete" in shutdown_log),
                "error": str(shutdown_error) if shutdown_error is not None else None,
                "bootLog": str(boot_log),
                "bootLogError": shutdown_log_error,
                "powerSequence": power_sequence,
                "powerSequenceError": power_sequence_error,
                "shutdownWait": shutdown_wait_record,
                "timeoutCapture": shutdown_capture,
                "runEvidence": str(artifacts / INSTALLER_RUN_EVIDENCE),
                "runEvidenceKept": sorted(kept),
                "runEvidenceError": retention_error,
            }
            (artifacts / "installer-shutdown.json").write_text(
                json.dumps(shutdown_receipt, indent=2) + "\n")
        except Exception as exc:
            if shutdown_error is None:
                raise JourneyUnmeasured(f"installer shutdown receipt unavailable: {exc}") from exc
            print(f"installer shutdown receipt unavailable: {exc}", file=sys.stderr)
    if shutdown_log_error is not None:
        raise JourneyUnmeasured(f"installer shutdown log unavailable: {shutdown_log_error}")
    if packaged and not shutdown_receipt["authenticPowerdown"]:
        raise JourneyError("installer supervisor exited without authentic guest POWERDOWN")
    if ata_access_ring_limit is not None and (
            run_evidence is None or run_evidence["ataAccessRing"]["status"] != "VERIFIED"):
        raise JourneyUnmeasured("installer ATA access-ring arm unverified in retained boot log")
    if packaged:
        # Keep the RAM image on every failed or unmeasured copy/shutdown. On PASS
        # use the retained bytes for explicit arms, since they supplied the verdict.
        (artifacts / "installer-exit-ram-image.json").write_text(json.dumps(
            _n().installer.retire_installer_exit_image(
                artifacts, kept_log if boot_log_pin else boot_log), indent=2) + "\n")
    return kept_log if boot_log_pin else boot_log


def journey_schedule_off_witness(events: list[dict[str, object]], target: Path) -> dict[str, object]:
    """#3013: the packaged journey turned the new Mac's Software Update schedule off at its stop.

    Two independent observations, both required: the supervisor's `stopped` event names the
    receipt state the app wrote (`disabled`), and the stopped disk itself reads mask 0 through
    the HFS+ reader (read-only). A missing event, any other state (`absent`, `refused`,
    `pending`) or a schedule still on is a JourneyError: this boundary is the claim's witness.
    It does NOT establish what Mac OS does with the cleared mask at a firing time; that is the
    separate pinned-clock boot recorded with the PR.
    """
    stopped = [e for e in events if e.get("event") == "stopped"]
    if not stopped:
        raise JourneyError("no packaged `stopped` event to carry the Software Update receipt")
    state = stopped[-1].get("softwareUpdateSchedule")
    try:
        sched = guest_software_update.read_schedule(target)
    except guest_software_update.ScheduleError as exc:
        raise JourneyError(f"stopped target's Software Update schedule unreadable: {exc}") from None
    witness = {"receiptState": state, "mask": sched.mask, "record": sched.raw.hex(),
               "schedule": sched.describe()}
    if state != "disabled" or sched.mask != 0:
        raise JourneyError(f"journey did not turn the Software Update schedule off: {witness}")
    return witness


def stop_packaged_boundary(vm_home: Path, proc: subprocess.Popen[str], boot_log: Path,
                           artifacts: Path, boundary: str, *, owned_pid=None) -> None:
    """Authentic packaged shutdown with a per-boundary receipt and a retained boot log.

    The install stage requests a guest Shut Down at four boundaries (installer, post-Restart
    target, mutated and restored targets); before #2502 all but the first failed with the
    same bare "authentic guest shutdown timed out", and the slot rundir that held the log was
    recycled within hours. That misattributed the 10-18 stall to the installer boot. The
    signal and no-retry rule are unchanged. Since the #2502 follow-up the 90 s bound is the
    BASE of the progress-aware wait (sse2e/shutdown_wait.py): a timeout still raises -- FAIL,
    or JourneyUnmeasured when the guest was still progressing at the cap on a loaded host --
    and a timed-out boundary SIGTERMs its exact emulator first so the exit drain, the exit
    [POWER-RECEIPT] and the boundary's RAM image describe the stalled guest.
    """
    requested = datetime.now(timezone.utc).isoformat(timespec="seconds")
    error = None
    wait: dict[str, object] | None = None
    capture: dict[str, object] | None = None
    passed = False
    try:
        options = {"owned_pid": owned_pid} if owned_pid else {}
        result = _n().installer.stop_authentically(
            vm_home, proc, boot_log=boot_log, capture=True, **options)
        if result is not None:
            wait = result.to_dict()
        passed = True
    except _n().installer.ShutdownTimeout as exc:
        # #2502: the wait already extended while the guest showed in-band progress; this is
        # its final verdict. UNMEASURED (load-confounded) is a distinct outcome, never a PASS.
        error = str(exc)
        wait, capture = exc.wait.to_dict(), exc.capture
        message = f"{boundary}: {exc}{power_signature_suffix(boot_log)}"
        if exc.wait.unmeasured:
            raise JourneyUnmeasured(message) from exc
        raise JourneyError(message) from exc
    except _n().installer.siliconsheep.AcceptanceError as exc:
        error = str(exc)
        raise JourneyError(f"{boundary}: {exc}{power_signature_suffix(boot_log)}") from exc
    finally:
        text = boot_log.read_text(errors="replace") if boot_log.exists() else ""
        retained = artifacts / f"{boundary}-boot.log"
        retained.write_text(text)
        image_name = _n().installer.target_exit_ram_image(boundary)
        if passed:
            # Same retention rule as the installer image (#2524): a passing boundary's memory
            # has no question attached, and the [EXIT-RAMDUMP] line stays in the receipt.
            ram_image = _n().installer.retire_installer_exit_image(
                artifacts, boot_log, image_name,
                reason="deleted: authentic shutdown passed at this boundary")
        else:
            image = artifacts / image_name
            ram_image = {"path": str(image), "retained": image.exists(),
                         "bytes": image.stat().st_size if image.exists() else None,
                         "exitLine": next((line for line in text.splitlines()
                                           if line.startswith("[EXIT-RAMDUMP] file=")), None)}
        receipt = {
            "schema": "native-boundary-shutdown/2",
            "boundary": boundary,
            "requestedUtc": requested,
            "observedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
            "supervisorExitCode": proc.poll(),
            "error": error,
            "bootLog": str(boot_log),
            "retainedBootLog": str(retained),
            "powerSequence": classify_host_power_sequence(text),
            "shutdownWait": wait,
            "timeoutCapture": capture,
            "termDumpDone": "[DUMP-DONE]" in text,
            "exitRamImage": ram_image,
        }
        (artifacts / f"{boundary}-shutdown.json").write_text(
            json.dumps(receipt, indent=2) + "\n")


def inspect_target_layout(target: Path, artifacts: Path) -> dict[str, object]:
    result = _n().subprocess.run(
        [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(target)],
        cwd=REPO, text=True, capture_output=True,
    )
    if result.returncode != 0:
        raise JourneyError((result.stderr or result.stdout).strip())
    layout = result.stdout
    if layout.count("Apple_Driver_ATA") < 2 or "Apple_HFS" not in layout:
        raise JourneyError(f"Drive Setup target lacks its ATA/HFS layout:\n{layout}")
    (artifacts / "installed-target-layout.txt").write_text(layout)
    return {"apm": layout.splitlines()}


def native_atapi_bootpath(iso: Path) -> dict[str, object]:
    """Derive the StartLib bootpath from the pinned optical medium's own APM."""
    result = _n().subprocess.run(
        [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(iso)],
        cwd=REPO, text=True, capture_output=True,
    )
    if result.returncode != 0:
        raise JourneyError((result.stderr or result.stdout).strip())
    lines = result.stdout.splitlines()
    if not any("Apple_Driver_ATAPI" in line for line in lines):
        raise JourneyError("installer source lacks an Apple_Driver_ATAPI partition")
    hfs = []
    for line in lines:
        match = re.match(r"^\s*(\d+)\s+Apple_HFS\s+", line)
        if match and "LK-boot" in line and "blessed=" in line:
            hfs.append(int(match.group(1)))
    if len(hfs) != 1:
        raise JourneyError("installer source lacks one blessed LK-boot Apple_HFS partition")
    # StartLib resolves the native driver's organic `atapi-disk` NR node and
    # compares this source-derived APM partition with the DQE. This selects the
    # optical boot volume; it does not alter a VCB, DQE, PRAM, or guest medium.
    path = f"/pci/mac-io/ata-3/atapi-disk@0:{hfs[0]}"
    return {"path": path, "partition": hfs[0], "apm": lines}


def wait_for_initialized_layout(target: Path, proc: subprocess.Popen[str],
                                timeout: float = 180.0) -> str:
    """Wait for Drive Setup's on-disk HFS+ result, not its intermediate window state."""
    deadline = _n().time.monotonic() + timeout
    previous = ""
    while _n().time.monotonic() < deadline and proc.poll() is None:
        result = _n().subprocess.run(
            [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(target)],
            cwd=REPO, text=True, capture_output=True,
        )
        layout = result.stdout if result.returncode == 0 else ""
        complete = "Apple_HFS" in layout and " vol='" in layout and " blessed=" in layout
        if complete and layout == previous:
            return layout
        previous = layout if complete else ""
        _n().time.sleep(1.0)
    raise JourneyError("Drive Setup did not produce a stable mounted HFS+ target layout")


def assert_iso_free_atapi(text: str, label: str, *, require_summary: bool,
                          product_boot: bool = False) -> None:
    """Prove an empty removable drive, distinguishing device probes from mounted media.

    `product_boot` (`sheep boot --system`) attaches no ATAPI device at all, so the
    empty-drive contract and summary lines do not exist; only "no optical media attached"
    can be established there, and that is all this then checks.
    """
    if "[ATAPI] backend:" in text or "NS_M18_ATAPI_IMAGE=" in text:
        raise JourneyError(f"{label} attached optical media")
    if product_boot:
        return
    if "[ATAPI] empty removable drive at device 1" not in text:
        raise JourneyError(f"{label} did not publish the empty-removable-drive contract")
    summaries = [
        line for line in text.splitlines() if line.startswith("[ATAPI-SHARED] reads=")
    ]
    if not require_summary:
        return
    if len(summaries) != 1:
        raise JourneyError(f"{label} did not publish one final ATAPI summary")
    summary = summaries[0]
    for expected in ("present=0", "blocks_read=0", "read10=0", "read12=0"):
        if expected not in summary.split():
            raise JourneyError(f"{label} ATAPI summary lacks {expected}: {summary}")


def cleanup() -> None:
    for proc in _n().ACTIVE:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=15.0)
            except _n().subprocess.TimeoutExpired:
                proc.kill()


