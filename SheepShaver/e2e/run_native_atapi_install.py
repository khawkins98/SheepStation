#!/usr/bin/env python3
"""Native Mac OS 9.2.x ISO + separate ATA target install/boot journey."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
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
from pathlib import Path
from typing import BinaryIO, Callable

from PIL import Image, ImageChops, ImageStat

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (fast_path, guest_software_update, install_ownership, install_patch_receipt, install_stall,
                   jit_native_map, native_nvram, newworld, session, shutdown_wait, uidump)
from sse2e import modal_alert as uidump_modal_alert
from sse2e.console_frame import RpcConsole
from sse2e.session import powerdown_ack_count, reset_ack_count
from sse2e.vnc import Vnc

import run_newworld
import run_newworld_virtual_memory as vm_gate
import run_installed_target_check as product_target
import run_golden_path
import run_siliconsheep_install as installer


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
HOST_LEASE = SHEEPSHAVER / "tools" / "ns-host-lease"
SLOT_BOOT = SHEEPSHAVER / "tools" / "ss-slot-boot.sh"
NATIVE_PREFS = SHEEPSHAVER / "tools" / "prefs-templates" / "newworld-native-atapi-922.prefs"
# #2503: the ROM this runner gives its non-packaged boots. `v02.27` (the 9.0.1 ROM,
# NATIVE_PREFS above) stays the default because a full install on v02.28 through this
# runner has not been run: an install exceeds the 6-minute boot cap that every check of
# this change was bounded by. `v02.28` is the ROM universal 9.2.2 media carries, and is
# what the packaged/golden arm already gets from SheepStation's media selection. It is
# offered only for 9.2.2, because 9.2.1 media does not carry that ROM, and it changes
# the ROM only: the installer profile's v0228 sibling differs from its parent in
# prefs/ASSETS and a read-only teardown queue dump, not in machine gates.
INSTALLER_ROMS = {
    "v02.27": (None, NATIVE_PREFS),
    "v02.28": ("newworld-native-atapi-922-v0228",
               SHEEPSHAVER / "tools" / "prefs-templates" / "newworld-native-atapi-922-v0228.prefs"),
}
ACTIVE: list[subprocess.Popen[str]] = []
# Native NVRAM (#2681) for this run's non-packaged launches: one private device for the
# installer boot AND the installed-target boot, as SheepStation's install path does. None
# (packaged runs, wire-off runs) keeps every launch command exactly as before.
NATIVE: native_nvram.LaunchInputs | None = None
LAST_ARTIFACTS: Path | None = None
# The installer launch whose slot rundir has not yet been copied into the stage artifacts
# (#2524). Set once the installer's boot.log is known; cleared by the one call that retains it.
PENDING_INSTALLER_EVIDENCE: dict[str, object] | None = None
# The named copy-stage verdict (#3245, sse2e/install_stall.py) of the last failed copy stage whose
# evidence was retained; the FAIL line appends it. Never read for PASS/FAIL or the exit code.
LAST_COPY_VERDICT: dict[str, object] | None = None
# #3245 review: the installer boot's patch-receipt verdict (sse2e/install_patch_receipt.py) and
# the structured facts it is judged against (guest release, packaged), set when the installer
# launches. An otherwise PASSING install whose receipt is enforced-failing exits 3 instead.
INSTALLER_PATCH_CONTEXT: dict[str, object] | None = None
LAST_PATCH_RECEIPT: dict[str, object] | None = None

# #1046: explicit, documented, behavior-preserving timing knobs for this journey's slower phases.
# Every default below is UNCHANGED from the original hardcoded value, so any existing caller that
# does not set these env vars behaves exactly as before. They exist because a caller driving this
# journey under a slower/JIT-cache-thrashing host (see #1046's follow-up issue on JIT chain-site
# saturation) needs to widen these budgets without a runner-side monkeypatch -- an
# un-overridable hard timeout is not agent-automatable. `int`/`float` conversion errors on a bad
# env value are deliberately NOT caught: fail loudly at startup, not with a silently-ignored
# override followed by a confusing timeout deep in the journey.
INSTALLER_BOOT_TIMEOUT = int(os.environ.get("NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT", "1200"))
SYSV_WAIT_TIMEOUT = float(os.environ.get("NS_E2E_NATIVE_ATAPI_SYSV_TIMEOUT", "150.0"))
SNAPSHOT_TIMEOUT = float(os.environ.get("NS_E2E_NATIVE_ATAPI_SNAPSHOT_TIMEOUT", "5.0"))
INSTALLER_COPY_DEADLINE_ERROR = "Mac OS installer did not complete within the timeout"



from sse2e.install_evidence import (
    register_install_owner,
    installer_copy_failure_outcome, write_installer_copy_stage_result, installer_copy_generation, LifecycleObservations, INSTALLER_RUNDIR_RECORDS, INSTALLER_RUN_EVIDENCE, installer_lease_emulator, open_installer_record, InstallerBootLogPin, installer_ata_ring_receipt, retain_installer_run_evidence, bind_installer_ata_ring, remember_installer_launch, installer_patch_failure, retain_pending_installer_evidence, run_installer_copy_stage, JourneyError, JourneyInconclusive, InstallerLeaseRefusal, JourneyUnmeasured, UNMEASURED_EXIT, REFUSAL_FILE_ENV, REFUSAL_NONCE_ENV, LOAD_REFUSAL_STATE, write_unmeasured_refusal, GuestRelease, GUEST_RELEASES, guest_release, native_install_witness, resolve_native_install_arm, installer_launch_config, validate_source_iso, SHADOW_SUMMARY_RE, MMIO_SITE_SUMMARY_RE, MMIO_SITE_EA_RE, MMIO_SITE_DIRECT_SUMMARY_RE, parse_invalidation_shadow_summary, parse_mmio_site_census, parse_mmio_site_direct, sha256, authenticate_921_drive_selection, authenticate_921_source_control, fresh_work_dir, immutable_file_identity, immutable_file_snapshot, clone_prepared_target, validate_no_target_control_receipt, validate_after_select_receipt, validate_after_info_receipt, recent_modal_app_event, classify_post_info_sample, advance_post_info_convergence, validate_license_decision_receipt, parse_usb_button_transitions, EXACT_ZERO_ACTION_USB, write_owned_usb_baseline, produce_license_decision_usb_evidence, validate_owned_usb_baseline, validate_single_usb_button_transition, held_decision_failure_reason, retained_sample_truth, held_frame_crops, has_installer_menu, bind_held_frame, exact_921_welcome, validate_held_disagree_control, own_control_bundle, recheck_owned_control_bundle,
)
from sse2e.install_lifecycle import (
    stopped_target_evidence, stopped_lifecycle_verdict, authenticate_stopped_shutdown, RECOVERY_SENTINEL, recovery_sentinel, resolve, create_packaged_request, launch_product_target, assert_product_vm_policy, vnc_port, unique_rpc_socket, open_guest_console, raw_pointer, raw_press, SLOT_SHUTDOWN_BASE_S, StopTimeout, wait_for_installer_endpoint, stop, _HOST_POWER_REQUEST, _POWER_RECEIPT, _GCLK_NAP, classify_host_power_sequence, power_signature_suffix, stop_installer_after_copy, journey_schedule_off_witness, stop_packaged_boundary, inspect_target_layout, native_atapi_bootpath, wait_for_initialized_layout, assert_iso_free_atapi, cleanup,
    bind_product_target, launch as _launch_impl,
)
from sse2e.install_stages import (
    PRESTART_SOURCE_SHA256, PRESTART_CALIBRATION_SHA256, PRESTART_CROPS, PRESTART_DISAGREE_HASHES, PRESTART_RUN_ARTIFACTS, _prestart_candidate_snapshots, _write_owned_snapshot, produce_prestart_calibration, recheck_prestart_calibration, validate_prestart_calibration_bundle, own_prestart_calibration_bundle, recheck_owned_prestart_calibration, ATA_SLAVE_BASELINE, ATAPI_COPY_BASELINE, ONE_START_ATA_CONTROL, ONE_START_ATAPI_CONTROL, parse_ata_slave_summary, copy_io_delta, exact_prestart_structure, exact_prestart_snapshot, PRESTART_CURSOR_COMPONENTS, PRESTART_CLOCK_BOX, PRESTART_MASKED_FRAME_SHA256, prestart_masked_frame_sha256, validate_prestart_cursor_relocation, copy_progress_signature, ONE_START_RECEIPT_SHA256, ONE_START_CONTROL_BUNDLE_SHA256, ONE_START_BANKED_EVIDENCE, ONE_START_CONTROL_OWNED, post_start_state, post_start_app_event, COPY_SHEET_STATIC_CROPS, COPY_SHEET_BAR_BOX, COPY_SHEET_SOURCE_SHA256, COPY_SHEET_SOURCE_EVIDENCE, COPY_SHEET_SECOND_SOURCE, COPY_SHEET_SECOND_SHA256, COPY_SHEET_SECOND_EVIDENCE, STAGE_TRANSITION_SOURCE_SHA256, STAGE_TRANSITION_BUNDLE_SHA256, STAGE_TRANSITION_NAMES_SHA256, INSTALLING_STATUS_SHA256, INSTALLING_ETA_SHA256, installing_stage_landmark, installer_worker_front_sheet_unobservable, copy_sheet_landmark_structure, advance_installing_epoch, bank_observed_copy_checkpoint, freeze_observed_progress_once, forward_watchdog_mark, validate_stage_transition_semantics, produce_copy_sheet_calibration, produce_stage_transition_calibration, recheck_stage_transition_calibration, validate_stage_transition_calibration, own_stage_transition_calibration, recheck_owned_stage_transition, recheck_copy_sheet_calibration, validate_copy_sheet_calibration, own_copy_sheet_calibration, recheck_owned_copy_sheet, admitted_copy_sheet_landmark, copy_sheet_landmark, advance_copy_sheet, retention_progress_key, _exact_one_start_contract, produce_one_start_control_bundle, recheck_one_start_control_bundle, validate_one_start_control_bundle, validate_one_start_receipt, own_one_start_receipt, recheck_owned_one_start, observe_one_start_copy, advance_held_post_convergence,
)

PENDING_LIFECYCLE: LifecycleObservations | None = None
register_install_owner(sys.modules[__name__])


def launch(*, profile: str, label: str, env: dict[str, str], expect: str,
           timeout: int = INSTALLER_BOOT_TIMEOUT,
           prefs: Path = NATIVE_PREFS) -> tuple[subprocess.Popen[str], run_newworld.OutputReader, Path]:
    return _launch_impl(
        profile=profile, label=label, env=env, expect=expect,
        timeout=timeout, prefs=prefs,
    )


def live_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser()
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--guest-release", choices=sorted(GUEST_RELEASES), default="922",
                        help="installer/target guest release (default: 922)")
    parser.add_argument("--rom", choices=["auto", *sorted(INSTALLER_ROMS)], default="auto",
                        help="ROM for non-packaged boots (default auto: v02.28 for a 9.2.2 "
                             "native-NVRAM run, else v02.27; v02.28 is 9.2.2-only, and "
                             "--packaged takes the ROM SheepStation selects)")
    native_nvram.add_argument(parser, default="auto", allow_auto=True)
    parser.add_argument("--target-size-gb", type=int, default=2,
                        help="fresh non-packaged target size, at least 2 GiB")
    parser.add_argument("--work", type=Path)
    parser.add_argument("--inspect-initial", action="store_true")
    parser.add_argument("--initialize-only", action="store_true",
                        help="initialize the authenticated 9.2.1 ATA target, then stop")
    parser.add_argument("--inspect-installer", action="store_true",
                        help="inspect 9.2.1 installer's first state using a prepared target clone")
    parser.add_argument("--inspect-installer-destination", action="store_true",
                        help="advance once from authenticated 9.2.1 Welcome and inspect next state")
    parser.add_argument("--inspect-installer-destination-no-target", action="store_true",
                        help="destination positive control with pinned optical media only")
    parser.add_argument("--inspect-installer-after-select", action="store_true",
                        help="select the calibrated 9.2.1 prepared destination exactly once")
    parser.add_argument("--no-target-control-receipt", type=Path,
                        help="PASS receipt required by --inspect-installer-after-select")
    parser.add_argument("--no-target-control-receipt-sha256")
    parser.add_argument("--no-target-control-png", type=Path)
    parser.add_argument("--no-target-control-png-sha256")
    parser.add_argument("--inspect-installer-after-info", action="store_true")
    parser.add_argument("--after-select-receipt", type=Path)
    parser.add_argument("--after-select-receipt-sha256")
    parser.add_argument("--after-select-png", type=Path)
    parser.add_argument("--after-select-png-sha256")
    parser.add_argument("--inspect-installer-license-decision", action="store_true")
    parser.add_argument("--after-info-receipt", type=Path)
    parser.add_argument("--after-info-receipt-sha256")
    parser.add_argument("--after-info-png", type=Path)
    parser.add_argument("--after-info-png-sha256")
    parser.add_argument("--inspect-installer-after-agree", action="store_true")
    parser.add_argument("--inspect-installer-held-disagree", action="store_true")
    parser.add_argument("--inspect-installer-held-agree", action="store_true")
    parser.add_argument("--inspect-installer-start-copy", action="store_true",
                        help="issue one calibrated Start and retain the first copy frontier")
    parser.add_argument("--inspect-installer-start-observer", action="store_true",
                        help="replay one Start then observe without any further guest input")
    parser.add_argument("--one-start-control-receipt", type=Path)
    parser.add_argument("--one-start-control-receipt-sha256")
    parser.add_argument("--one-start-control-bundle", type=Path)
    parser.add_argument("--one-start-control-bundle-sha256")
    parser.add_argument("--copy-sheet-calibration-receipt", type=Path)
    parser.add_argument("--copy-sheet-calibration-receipt-sha256")
    parser.add_argument("--stage-transition-calibration-receipt", type=Path)
    parser.add_argument("--stage-transition-calibration-receipt-sha256")
    parser.add_argument("--prestart-calibration-receipt", type=Path)
    parser.add_argument("--prestart-calibration-receipt-sha256")
    parser.add_argument("--held-disagree-control-receipt", type=Path)
    parser.add_argument("--held-disagree-control-receipt-sha256")
    parser.add_argument("--license-decision-receipt", type=Path)
    parser.add_argument("--license-decision-receipt-sha256")
    parser.add_argument("--license-decision-png", type=Path)
    parser.add_argument("--license-decision-png-sha256")
    parser.add_argument("--prepared-target", type=Path,
                        help="stopped initialize-only target to clone for --inspect-installer")
    parser.add_argument("--prepared-target-sha256",
                        help="initialize-only receipt SHA-256 for --prepared-target")
    parser.add_argument("--copy-phase-only", action="store_true",
                        help="stop after authentic install, layout inspection, and source-hash check")
    parser.add_argument("--ata-access-ring", choices=("on", "off"),
                        help="select ring recording for a fresh packaged copy-only install")
    parser.add_argument("--packaged-seed", type=Path,
                        help="clone a stopped, preformatted 2 GiB ATA disk for a packaged "
                             "copy-only install without using the host preformatter")
    parser.add_argument("--packaged", action="store_true",
                        help="exercise SheepStation's packaged create/launch/role lifecycle")
    parser.add_argument("--existing-library", type=Path,
                        help="reuse a VM library populated by the SheepStation WebView")
    parser.add_argument("--existing-vm-id",
                        help="reuse this WebView-created VM instead of creating one through the CLI")
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    return parser


def _main(raw_argv: list[str], parser: argparse.ArgumentParser,
          args: argparse.Namespace) -> int:
    global LAST_ARTIFACTS, PENDING_LIFECYCLE, NATIVE
    global INSTALLER_PATCH_CONTEXT
    guest = guest_release(args.guest_release)
    if args.target_size_gb < 2:
        parser.error("--target-size-gb must be at least 2")
    if bool(args.existing_library) != bool(args.existing_vm_id):
        parser.error("--existing-library and --existing-vm-id must be supplied together")
    packaged = args.packaged or args.existing_library is not None
    ata_access_ring_limit = None
    if args.ata_access_ring is not None:
        if not (args.packaged and args.copy_phase_only and args.existing_library is None
                and not args.inspect_initial):
            parser.error("--ata-access-ring requires a fresh --packaged --copy-phase-only run")
        if os.environ.get(installer.FAILURE_EVIDENCE_ENV, "1") == "0":
            parser.error("--ata-access-ring requires installer TERM/RAM failure evidence")
        ata_access_ring_limit = 256 if args.ata_access_ring == "on" else 0
    if args.packaged_seed is not None:
        if not (args.packaged and args.copy_phase_only and args.existing_library is None):
            parser.error("--packaged-seed requires a fresh --packaged --copy-phase-only run")
        if os.environ.get("NS_PREFORMAT_SYSTEM_DISK") != "0":
            parser.error("--packaged-seed requires NS_PREFORMAT_SYSTEM_DISK=0")
        args.packaged_seed = args.packaged_seed.resolve()
        if not args.packaged_seed.is_file() or args.packaged_seed.stat().st_size != 2 * 1024**3:
            parser.error("--packaged-seed must be a preformatted 2 GiB disk image")
    if packaged and args.guest_release != "922":
        parser.error("packaged native lifecycle currently owns only Mac OS 9.2.2")
    # A packaged run never reads INSTALLER_ROMS: SheepStation picks the ROM from the
    # medium. Accepting --rom there would record a choice that did not happen.
    if packaged and args.rom not in ("auto", "v02.27"):
        parser.error("--rom applies only to non-packaged boots; SheepStation selects the ROM")
    try:
        args.rom, args.native_nvram = resolve_native_install_arm(
            args.rom, args.native_nvram, args.guest_release, packaged)
    except ValueError as exc:
        parser.error(str(exc))
    try:
        installer_profile, launch_prefs = installer_launch_config(args.guest_release, args.rom)
    except JourneyError as exc:
        parser.error(str(exc))
    native_map_enabled = os.environ.get("NS_E2E_INSTALL_JIT_NATIVE_MAP", "0") != "0"
    if native_map_enabled and not args.copy_phase_only:
        parser.error("installer native-map attribution requires --copy-phase-only")
    if args.initialize_only and args.guest_release != "921":
        parser.error("--initialize-only owns only the calibrated Mac OS 9.2.1 Drive Setup")
    if args.initialize_only and (args.inspect_initial or args.copy_phase_only):
        parser.error("--initialize-only cannot be combined with another bounded phase")
    no_target_control = args.inspect_installer_destination_no_target
    after_select = args.inspect_installer_after_select
    after_info = args.inspect_installer_after_info
    license_decision = args.inspect_installer_license_decision
    after_agree = args.inspect_installer_after_agree
    held_disagree = args.inspect_installer_held_disagree
    start_observer = args.inspect_installer_start_observer
    start_copy = args.inspect_installer_start_copy or start_observer
    held_agree = args.inspect_installer_held_agree or start_copy
    held_decision = "Disagree" if held_disagree else "Agree" if held_agree else None
    disagree_control_inputs = (args.held_disagree_control_receipt,
                               args.held_disagree_control_receipt_sha256)
    if any(bool(value) != held_agree for value in disagree_control_inputs):
        parser.error("held Agree requires held-Disagree control receipt and SHA-256")
    if held_disagree and any(disagree_control_inputs):
        parser.error("held Disagree cannot consume its own control receipt")
    if args.held_disagree_control_receipt_sha256 and not re.fullmatch(
            r"[0-9a-f]{64}", args.held_disagree_control_receipt_sha256):
        parser.error("held-Disagree control SHA-256 must be 64 lowercase hex digits")
    calibration_inputs = (args.prestart_calibration_receipt,
                          args.prestart_calibration_receipt_sha256)
    if any(bool(value) != start_copy for value in calibration_inputs):
        parser.error("one-Start copy discovery requires calibration receipt and SHA-256")
    if args.prestart_calibration_receipt_sha256 and not re.fullmatch(
            r"[0-9a-f]{64}", args.prestart_calibration_receipt_sha256):
        parser.error("preStart calibration SHA-256 must be 64 lowercase hex digits")
    if start_observer and (args.one_start_control_receipt or
                           args.one_start_control_receipt_sha256):
        parser.error("post-Start observer requires self-contained one-Start bundle, "
                     "not the historical receipt")
    one_start_inputs = (args.one_start_control_bundle,
                        args.one_start_control_bundle_sha256)
    if any(bool(value) != start_observer for value in one_start_inputs):
        parser.error("post-Start observer requires exact one-Start control bundle and SHA-256")
    if args.one_start_control_bundle_sha256 and not re.fullmatch(
            r"[0-9a-f]{64}", args.one_start_control_bundle_sha256):
        parser.error("one-Start control bundle SHA-256 must be 64 lowercase hex digits")
    copy_sheet_inputs = (args.copy_sheet_calibration_receipt,
                         args.copy_sheet_calibration_receipt_sha256)
    if any(bool(value) != start_observer for value in copy_sheet_inputs):
        parser.error("post-Start observer requires copy-sheet calibration receipt and SHA-256")
    stage_inputs = (args.stage_transition_calibration_receipt,
                    args.stage_transition_calibration_receipt_sha256)
    if any(bool(value) != start_observer for value in stage_inputs):
        parser.error("post-Start observer requires A/B/C stage calibration receipt and SHA-256")
    decision_action_sequence = after_agree or held_decision is not None
    decision_sequence = license_decision or decision_action_sequence
    info_sequence = after_info or decision_sequence
    select_sequence = after_select or info_sequence
    installer_inspection = (args.inspect_installer or args.inspect_installer_destination or
                            no_target_control or after_select or after_info or decision_sequence)
    if sum((args.inspect_installer, args.inspect_installer_destination,
            no_target_control, after_select, after_info, license_decision, after_agree,
            held_disagree, args.inspect_installer_held_agree,
            args.inspect_installer_start_copy, start_observer)) > 1:
        parser.error("choose one installer inspection frontier")
    if sum((held_disagree, args.inspect_installer_held_agree, start_copy,
            after_agree, license_decision)) > 1:
        parser.error("choose one license decision diagnostic/action frontier")
    if installer_inspection and args.guest_release != "921":
        parser.error("installer inspection arms own only Mac OS 9.2.1")
    target_inspection = installer_inspection and not no_target_control
    if target_inspection != bool(args.prepared_target) or \
            target_inspection != bool(args.prepared_target_sha256):
        parser.error("installer inspection requires --prepared-target and its receipt SHA-256")
    if args.prepared_target_sha256 and not re.fullmatch(
            r"[0-9a-f]{64}", args.prepared_target_sha256):
        parser.error("--prepared-target-sha256 must be 64 lowercase hex digits")
    control_inputs = (args.no_target_control_receipt,
                      args.no_target_control_receipt_sha256,
                      args.no_target_control_png, args.no_target_control_png_sha256)
    if any(bool(value) != select_sequence for value in control_inputs):
        parser.error("--inspect-installer-after-select requires receipt+PNG paths and SHA-256s")
    for value in (args.no_target_control_receipt_sha256,
                  args.no_target_control_png_sha256):
        if value and not re.fullmatch(r"[0-9a-f]{64}", value):
            parser.error("control SHA-256 values must be 64 lowercase hex digits")
    control_receipt_identity = (immutable_file_identity(args.no_target_control_receipt)
                                if select_sequence else None)
    control_png_identity = (immutable_file_identity(args.no_target_control_png)
                            if select_sequence else None)
    if select_sequence and (
            control_receipt_identity["sha256"] != args.no_target_control_receipt_sha256 or
            control_png_identity["sha256"] != args.no_target_control_png_sha256):
        raise JourneyError("no-target control artifact differs from caller SHA-256")
    control_receipt = (validate_no_target_control_receipt(
        args.no_target_control_receipt, guest) if select_sequence else None)
    if select_sequence and immutable_file_identity(args.no_target_control_receipt) != \
            control_receipt_identity:
        raise JourneyError("no-target control receipt changed during admission")
    control_crop_hashes = None
    if select_sequence:
        with Image.open(args.no_target_control_png) as handle:
            control_frame = handle.convert("RGB")
        control_crop_hashes = {
            "targetPopup": hashlib.sha256(
                control_frame.crop((199, 194, 379, 214)).tobytes()).hexdigest(),
            "destinationFacts": hashlib.sha256(
                control_frame.crop((89, 219, 548, 315)).tobytes()).hexdigest(),
        }
        if control_crop_hashes != {
                "targetPopup": "974e1c4104b6a7bd1f2ebe2b44fc2fcb3566d59a65e3107e8c29f9bde18ce7e8",
                "destinationFacts": "ccef9dcb85379aca6b8b788b4aac14cdd6433d9e5159402328c0451738d3ef54"}:
            raise JourneyError("no-target control PNG crops differ from banked calibration")
    prior_inputs = (args.after_select_receipt, args.after_select_receipt_sha256,
                    args.after_select_png, args.after_select_png_sha256)
    if any(bool(value) != info_sequence for value in prior_inputs):
        parser.error("--inspect-installer-after-info requires after-Select receipt+PNG hashes")
    for value in (args.after_select_receipt_sha256, args.after_select_png_sha256):
        if value and not re.fullmatch(r"[0-9a-f]{64}", value):
            parser.error("after-Select SHA-256 values must be 64 lowercase hex digits")
    after_select_receipt_identity = (immutable_file_identity(args.after_select_receipt)
                                     if info_sequence else None)
    after_select_png_identity = (immutable_file_identity(args.after_select_png)
                                 if info_sequence else None)
    if info_sequence and (after_select_receipt_identity["sha256"] !=
                       args.after_select_receipt_sha256 or
                       after_select_png_identity["sha256"] != args.after_select_png_sha256):
        raise JourneyError("after-Select admission artifact differs from caller SHA-256")
    after_select_receipt = (validate_after_select_receipt(
        args.after_select_receipt, guest) if info_sequence else None)
    info_inputs = (args.after_info_receipt, args.after_info_receipt_sha256,
                   args.after_info_png, args.after_info_png_sha256)
    if any(bool(value) != decision_sequence for value in info_inputs):
        parser.error("--inspect-installer-license-decision requires after-Info receipt+PNG hashes")
    for value in (args.after_info_receipt_sha256, args.after_info_png_sha256):
        if value and not re.fullmatch(r"[0-9a-f]{64}", value):
            parser.error("after-Info SHA-256 values must be 64 lowercase hex digits")
    after_info_receipt_identity = (immutable_file_identity(args.after_info_receipt)
                                   if decision_sequence else None)
    after_info_png_identity = (immutable_file_identity(args.after_info_png)
                               if decision_sequence else None)
    if decision_sequence and (
            after_info_receipt_identity["sha256"] != args.after_info_receipt_sha256 or
            after_info_png_identity["sha256"] != args.after_info_png_sha256):
        raise JourneyError("after-Info admission artifact differs from caller SHA-256")
    after_info_receipt = (validate_after_info_receipt(
        args.after_info_receipt, guest) if decision_sequence else None)
    after_info_admission_crops = None
    if decision_sequence:
        with Image.open(args.after_info_png) as handle:
            admitted_info = handle.convert("RGB")
        after_info_admission_crops = {
            "header": hashlib.sha256(admitted_info.crop(
                (70, 109, 558, 156)).tobytes()).hexdigest(),
            "page": hashlib.sha256(admitted_info.crop(
                (70, 156, 557, 363)).tobytes()).hexdigest(),
        }
        if after_info_admission_crops != {
                "header": "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
                "page": "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11"}:
            raise JourneyError("after-Info admission PNG differs from banked license page")
    decision_inputs = (args.license_decision_receipt,
                       args.license_decision_receipt_sha256,
                       args.license_decision_png, args.license_decision_png_sha256)
    if any(bool(value) != decision_action_sequence for value in decision_inputs):
        parser.error("license decision action arms require decision receipt+PNG hashes")
    decision_receipt_identity = (immutable_file_identity(args.license_decision_receipt)
                                 if decision_action_sequence else None)
    decision_png_identity = (immutable_file_identity(args.license_decision_png)
                             if decision_action_sequence else None)
    for value in (args.license_decision_receipt_sha256,
                  args.license_decision_png_sha256):
        if value and not re.fullmatch(r"[0-9a-f]{64}", value):
            parser.error("license-decision SHA-256 values must be 64 lowercase hex digits")
    if decision_action_sequence and (
            decision_receipt_identity["sha256"] != args.license_decision_receipt_sha256 or
            decision_png_identity["sha256"] != args.license_decision_png_sha256):
        raise JourneyError("license-decision admission differs from caller hashes")
    decision_receipt = (validate_license_decision_receipt(
        args.license_decision_receipt, guest) if decision_action_sequence else None)
    if decision_action_sequence:
        with Image.open(args.license_decision_png) as handle:
            decision_frame = handle.convert("RGB")
        decision_crops = {
            "header": hashlib.sha256(decision_frame.crop(
                (70, 109, 558, 156)).tobytes()).hexdigest(),
            "page": hashlib.sha256(decision_frame.crop(
                (70, 156, 557, 363)).tobytes()).hexdigest()}
        if decision_crops != decision_receipt["licenseDecisionFrontier"]["cropHashes"]:
            raise JourneyError("license-decision admission PNG differs from receipt pixels")
    decision_usb_log = None
    decision_usb_log_identity = None
    decision_usb_before = None
    decision_usb_source_bytes = None
    if held_decision is not None:
        try:
            decision_usb_log = Path(
                decision_receipt["usbBaselineEvidence"]["ownedPath"]).resolve()
        except (KeyError, TypeError) as exc:
            raise JourneyError("license-decision receipt lacks owned USB evidence") from exc
        decision_usb_log_identity, decision_usb_source_bytes = \
            immutable_file_snapshot(decision_usb_log)
        decision_usb_before = parse_usb_button_transitions(
            decision_usb_source_bytes.decode(errors="replace"))
        if (decision_usb_log_identity !=
                decision_receipt["usbBaselineEvidence"]["ownedIdentity"] or
                decision_usb_before != EXACT_ZERO_ACTION_USB):
            raise JourneyError("license-decision owned USB baseline differs at admission")
    disagree_control_bundle = (validate_held_disagree_control(
        args.held_disagree_control_receipt,
        args.held_disagree_control_receipt_sha256, guest) if held_agree else None)
    prestart_calibration_bundle = (validate_prestart_calibration_bundle(
        args.prestart_calibration_receipt,
        args.prestart_calibration_receipt_sha256) if start_copy else None)
    one_start_bundle = (validate_one_start_control_bundle(
        args.one_start_control_bundle, args.one_start_control_bundle_sha256)
        if start_observer else None)
    copy_sheet_bundle = (validate_copy_sheet_calibration(
        args.copy_sheet_calibration_receipt, args.copy_sheet_calibration_receipt_sha256)
        if start_observer else None)
    stage_transition_bundle = (validate_stage_transition_calibration(
        args.stage_transition_calibration_receipt,
        args.stage_transition_calibration_receipt_sha256) if start_observer else None)
    if installer_inspection and (args.inspect_initial or args.initialize_only or
                                 args.copy_phase_only or packaged):
        parser.error("installer inspection is a standalone non-packaged bounded phase")

    if args.native_nvram == "on" and not native_nvram.wrapped():
        # Re-run the whole journey under the shared creator so the installer boot and the
        # installed-target boot share one private device and one held lease.
        try:
            root = Path(tempfile.mkdtemp(prefix="native-install-nvram-")).resolve()
            code = native_nvram.wrap([*raw_argv, "--native-nvram", "on", "--rom", args.rom],
                                     Path(__file__).resolve(), root)
        except native_nvram.Unavailable as exc:
            raise JourneyInconclusive(str(exc)) from exc
        if native_nvram.refused(code):
            raise JourneyInconclusive("native NVRAM creator refused the launch")
        return code
    if args.native_nvram == "on":
        try:
            NATIVE = native_nvram.launch_inputs("on")
        except native_nvram.Unavailable as exc:
            raise JourneyInconclusive(str(exc)) from exc
    work = fresh_work_dir(args.work)
    artifacts = work / "artifacts"
    ui = work / "ui"
    artifacts.mkdir()
    disagree_control_provenance = (own_control_bundle(disagree_control_bundle, artifacts)
                                   if held_agree else None)
    prestart_calibration_provenance = (own_prestart_calibration_bundle(
        prestart_calibration_bundle, artifacts) if start_copy else None)
    one_start_provenance = (own_one_start_receipt(one_start_bundle, artifacts)
                            if start_observer else None)
    copy_sheet_provenance = (own_copy_sheet_calibration(copy_sheet_bundle, artifacts)
                             if start_observer else None)
    stage_transition_provenance = (own_stage_transition_calibration(
        stage_transition_bundle, artifacts) if start_observer else None)
    if start_copy and not recheck_owned_prestart_calibration(
            prestart_calibration_provenance):
        raise JourneyError("owned preStart calibration failed before launch")
    if start_observer and not recheck_owned_one_start(one_start_provenance):
        raise JourneyError("owned one-Start control failed before launch")
    if start_observer and not recheck_owned_copy_sheet(copy_sheet_provenance):
        raise JourneyError("owned copy-sheet calibration failed before launch")
    if start_observer and not recheck_owned_stage_transition(stage_transition_provenance):
        raise JourneyError("owned A/B/C stage calibration failed before launch")
    run_usb_baseline = None
    run_usb_baseline_path = None
    if held_decision is not None:
        run_usb_baseline_path = artifacts / "admitted-license-decision-usb-baseline.log"
        run_usb_baseline = write_owned_usb_baseline(
            decision_usb_source_bytes, run_usb_baseline_path)
        run_usb_baseline["admittedSourcePath"] = str(decision_usb_log)
        run_usb_baseline["admittedSourceIdentity"] = decision_usb_log_identity
    LAST_ARTIFACTS = artifacts
    owned = args.claimed_adapter
    lifecycle = PENDING_LIFECYCLE = LifecycleObservations(artifacts, owned)
    iso = args.iso.resolve() if args.iso else resolve(guest.asset)
    iso_before = validate_source_iso(iso, guest)
    adapter = None
    vm_id = None
    vm_home = None
    profile = None

    def launch_packaged(overlays):
        proc = adapter.launch(vm_id, dict(overlays))
        if owned is None:
            installer.ACTIVE_LAUNCHES.append((proc, vm_home))
        return proc, run_newworld.OutputReader(proc)

    def packaged_log(proc, previous=None, expected_generation=None):
        gen = expected_generation if expected_generation is not None else 1
        if owned is not None:
            return owned.wait_for_boot(
                proc, previous, installer.PACKAGED_BOOT_LOG_TIMEOUT_SECONDS,
                expected_generation=gen,
            )
        if previous is None:
            return installer.wait_for_packaged_boot_log(vm_home, proc)
        return installer.wait_for_new_packaged_boot_log(
            vm_home, previous, proc, expected_generation=gen,
        )

    def owned_pid(proc, log):
        return (lambda: owned.emulator_pid(proc, log)) if owned is not None else None

    if packaged:
        adapter = owned or installer.siliconsheep.PackagedAcceptance(
            args.package_binary, work / "VMs", emulator=args.emulator)
        # #29: this process drives the packaged guest over RPC/SHM, so it must be the engine's
        # console owner. The app checks that this PID is its parent.
        adapter.console_owner_pid = os.getpid()
        library = adapter.library
        if args.existing_vm_id is not None:
            vm_id = args.existing_vm_id
            existing = adapter.profile(vm_id)
            profile = existing["profile"]
            (artifacts / "webview-created.json").write_text(
                json.dumps(existing, indent=2) + "\n")
        else:
            request = work / "create.json"
            create_packaged_request(request, iso)
            created = adapter.create(request)
            profile = created["profile"]
            vm_id = str(profile["id"])
            (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")
        vm_home = library / vm_id
        target = Path(profile["system_disk"])
        if owned is not None:
            owned.claim.verify(target)
        if not (
            profile.get("storage_topology") == "native-separate-v1"
            and profile.get("installer_media") == str(iso)
            and profile.get("newworld_boot_role") == "installer"
            and profile.get("disk_paths") == [str(target)]
        ):
            raise JourneyError("packaged create did not preserve explicit native storage roles")
        if (vm_home / "combined.dsk").exists():
            raise JourneyError("packaged native create manufactured a compatibility combined.dsk")
        durable_large_files = sorted(
            path.name for path in vm_home.iterdir()
            if path.is_file() and path.stat().st_size >= 1024 * 1024 * 1024
        )
        # #2653: the system disk is named after the Mac, so the expected file is whatever the
        # manifest's system_disk names -- never an assumed system.dsk.
        if target.parent.resolve() != vm_home.resolve() or durable_large_files != [target.name]:
            raise JourneyError(
                f"packaged native bundle has unexpected durable large files: {durable_large_files}")
        if args.packaged_seed is not None:
            if profile.get("system_disk_format") != "blank":
                raise JourneyError("packaged seed requires a fresh blank VM-owned target")
            # The two canary arms start with identical writable bytes. Clone the stopped
            # fixture over the fresh target before launch, keeping the source out of the VM.
            staged_seed = work / "prepared-target.dsk"
            seed_receipt = clone_prepared_target(args.packaged_seed, staged_seed)
            staged_seed.replace(target)
            (artifacts / "packaged-seed.json").write_text(json.dumps({
                "sourceSha256": seed_receipt["sourceSha256"], "target": str(target),
            }, indent=2) + "\n")
    else:
        target = None if no_target_control else work / "target.dsk"
        if no_target_control:
            prepared_layout = prepared_clone = None
        elif installer_inspection:
            prepared_layout = inspect_target_layout(args.prepared_target.resolve(), artifacts)
            prepared_clone = clone_prepared_target(args.prepared_target, target)
            if prepared_clone["sourceSha256"] != args.prepared_target_sha256:
                raise JourneyError(
                    "prepared target differs from the initialize-only receipt SHA-256")
        else:
            prepared_layout = prepared_clone = None
            subprocess.run(
                [str(SHEEP), "media", "create", str(target), "--size",
                 f"{args.target_size_gb}G"],
                cwd=REPO, check=True,
            )

    base_env = {
        "NS_M18_ATAPI_IMAGE": str(iso),
        "NS_M18_NW_DISK_AUTOMOUNT": "1",
        "NS_INPUT_LOCKOUT": "1",
        "NS_UI_DUMP_DIR": str(ui),
    }
    if target is not None:
        base_env["NS_M18_ATA_SLAVE_IMAGE"] = str(target)
    elif no_target_control:
        # `ss-slot-boot.sh --setenv KEY=` exports an explicit empty value into
        # the child, overriding any ambient caller value. Omitting the key would
        # let a shell-level NS_M18_ATA_SLAVE_IMAGE silently defeat this control.
        base_env["NS_M18_ATA_SLAVE_IMAGE"] = ""
    optical_boot = None
    if installer_inspection:
        optical_boot = native_atapi_bootpath(iso)
        base_env["NS_M18_OFCI_BOOTPATH"] = optical_boot["path"]
    if os.environ.get("NS_E2E_STORAGE_IO_PROFILE", "0") != "0":
        base_env["NS_STORAGE_IO_PROFILE"] = "1"
    base_env.update(installer.guest_sampler_overlays())
    native_expect = (
        "[ATAPI-SHARED] reads=;;"
        f"[SYSV] osVersion=0x{guest.sysv};;[READY] desktop settled"
    )
    lifecycle.observe("installer-boot", "launch-requested")
    ata_ring_guard = None
    if adapter is not None:
        assert vm_id is not None and vm_home is not None
        # #2524: only the installer launch carries exit evidence (TERM-DUMP drain + RAM
        # image into this stage's artifacts); see installer.installer_failure_evidence.
        invocation_start = int(time.time())
        proc, _reader = launch_packaged(installer.launch_overlays(
            ui, failure_evidence=artifacts, ata_access_ring_limit=ata_access_ring_limit))
        if ata_access_ring_limit is None:
            boot_log = packaged_log(proc)
        else:
            ata_ring_guard = bind_installer_ata_ring(proc, invocation_start, adapter.emulator)
            boot_log = ata_ring_guard.identity.run_dir / "boot.log"
        if boot_log is None:
            raise JourneyError("packaged native installer did not publish an authoritative log")
    else:
        proc, _reader, boot_log = launch(
            profile=installer_profile, label=f"e2e-native-atapi-install-{args.guest_release}",
            env=base_env, expect=native_expect,
            timeout=(3900 if start_observer else INSTALLER_BOOT_TIMEOUT),
            prefs=launch_prefs,
        )
    # #2524: register the rundir even if an explicit arm's log cannot be opened.
    installer_pid, ata_ring_lease, boot_log_pin = remember_installer_launch(
        artifacts, boot_log, proc, owned_pid=owned_pid(proc, boot_log),
        ata_access_ring_limit=ata_access_ring_limit, ata_ring_guard=ata_ring_guard, reader=_reader)
    # #3245 review: this launch is THE installer boot (the only one that runs Mac OS Install);
    # the guest release is the runner's own argument, not a guess from a file name.
    INSTALLER_PATCH_CONTEXT = {"guestRelease": args.guest_release, "packaged": packaged}
    endpoint, sysv = wait_for_installer_endpoint(
        boot_log, proc, guest, boot_log_pin=boot_log_pin, installer_pid=installer_pid,
        rpc_console=packaged or session.resolve_console_transport() == "shm")
    vnc = open_guest_console(endpoint)
    try:
        if installer_pid is not None:
            installer_pid()
        snap = installer.wait_for_no_dialog(ui, proc)
        # Reuse this existing probe boundary; do not wait longer or infer READY from SYSV.
        ready_options = {"read_log": boot_log_pin.read_available} if boot_log_pin else {}
        lifecycle.installer_ready(boot_log, vm_home, **ready_options)
        (artifacts / "finder-ui.txt").write_text(snap.render() + "\n")
        # At the first-user 1024x768 default, Finder can dismiss its startup dialog before
        # opening the installer volume window. The older 640x480 gate happened to observe the
        # later state. Require and focus the actual source window before type-to-selecting a
        # child; otherwise the harness searches the Desktop for "Utilities".
        if not snap.find(title=guest.source_volume, visible=True):
            try:
                snap = uidump.wait_for_window(ui, title=guest.source_volume, timeout=15.0)
            except TimeoutError as exc:
                raise JourneyError("Finder did not publish the installer volume window") from exc
        source_windows = snap.find(title=guest.source_volume, visible=True)
        if not source_windows:
            raise JourneyError(f"installer volume disappeared:\n{snap.render()}")
        if snap.front_window() is not source_windows[0]:
            source = source_windows[0]
            title_y = max(source.struct_bounds.top + 8, source.content_bounds.top - 8)
            vnc.click_when_converged((source.struct_bounds.left + source.struct_bounds.right) // 2,
                                     title_y)
            time.sleep(1.0)
            snap = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
        if snap.front_window() is None or snap.front_window().title != guest.source_volume:
            raise JourneyError(f"installer volume could not be focused:\n{snap.render()}")
        (artifacts / "installer-volume-ui.txt").write_text(snap.render() + "\n")
        if installer_inspection:
            # This Finder item/window pair is the existing measured launch seam.
            # Stop at its first published UI: no Continue/Install/Start action is
            # admitted until this 9.2.1 state has its own destination calibration.
            first_installer = installer.finder_open_and_wait(
                vnc, ui, proc, "Mac OS Install",
                window_title=guest.installer_window)
            (artifacts / "installer-first-ui.txt").write_text(
                first_installer.render() + "\n")
            (artifacts / "installer-first-ui.json").write_text(
                json.dumps(first_installer.raw, indent=2) + "\n")
            vnc.capture(str(artifacts / "installer-first.png"))
            front = first_installer.front_window()
            if front is None or front.title != guest.installer_window:
                raise JourneyInconclusive(
                    "9.2.1 installer did not publish its first authenticated window")
            buttons = [{"text": item.text, "actionable": item.actionable,
                        "rect": [item.rect.left, item.rect.top,
                                 item.rect.right, item.rect.bottom]}
                       for item in front.items if item.type == "button"]
            button_state = [(button["text"], button["actionable"]) for button in buttons]
            if button_state != [("Go Back", False), ("Continue", True)]:
                raise JourneyInconclusive(
                    f"9.2.1 installer first controls differ from calibration: {button_state}")
            next_state = None
            if args.inspect_installer_destination or no_target_control or select_sequence:
                def structure(snapshot):
                    candidate = snapshot.front_window()
                    if candidate is None:
                        return None
                    return (candidate.title, candidate.active, candidate.visible,
                            tuple(
                        (item.type, item.text, item.actionable, item.enabled,
                         item.live_state, item.hidden)
                        for item in candidate.items))

                def menu_is_installer(snapshot):
                    bar = snapshot.menu_bar
                    if bar is None:
                        return False
                    texts = [item.text for menu in bar.menus for item in menu.items]
                    return ("About Mac OS Install..." in texts and
                            "Hide Mac OS Install" in texts and
                            "Mac OS Install" in texts)

                def persist_abnormal(snapshot, reason):
                    (artifacts / "installer-next-abnormal-ui.txt").write_text(
                        snapshot.render() + "\n")
                    (artifacts / "installer-next-abnormal-ui.json").write_text(
                        json.dumps(snapshot.raw, indent=2) + "\n")
                    vnc.capture(str(artifacts / "installer-next-abnormal.png"))
                    raise JourneyInconclusive(reason)

                welcome_structure = structure(first_installer)
                continues = [item for item in front.items
                             if item.type == "button" and item.text == "Continue" and
                             item.actionable is True and item.live_state == "live" and
                             item.hidden is False]
                if len(continues) != 1:
                    raise JourneyInconclusive(
                        "Welcome lacks one typed live actionable Continue control")
                uidump.click_item(vnc, first_installer, front, text="Continue", settle=0.5)
                deadline = time.monotonic() + 30.0
                stable = []
                previous_signature = None
                while time.monotonic() < deadline:
                    candidate = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                    candidate_front = candidate.front_window()
                    if candidate.modal_active:
                        persist_abnormal(candidate, "post-Continue state became modal")
                    if (candidate_front is None or
                            candidate_front.title != guest.installer_window):
                        persist_abnormal(candidate,
                                         "post-Continue front application/title changed")
                    if (not candidate_front.active or not candidate_front.visible or
                            not menu_is_installer(candidate)):
                        persist_abnormal(candidate,
                                         "post-Continue installer identity is not active/visible")
                    signature = structure(candidate)
                    if not candidate_front.items or signature == welcome_structure:
                        stable.clear()
                        previous_signature = None
                        time.sleep(0.5)
                        continue
                    destructive = [item.text for item in candidate_front.items
                                   if item.actionable is True and any(
                                       token in item.text.casefold()
                                       for token in ("install", "start", "update", "erase",
                                                     "initialize"))]
                    if destructive:
                        persist_abnormal(
                            candidate,
                            f"post-Continue state exposes destructive actions: {destructive}")
                    go_back = [item for item in candidate_front.items
                               if item.type == "button" and item.text == "Go Back" and
                               item.actionable is True and item.live_state == "live" and
                               item.hidden is False]
                    if len(go_back) != 1:
                        persist_abnormal(candidate,
                                         "post-Continue state lacks live actionable Go Back")
                    nonce, ticks = candidate.nonce, candidate.raw.get("ticks")
                    fresh = (isinstance(nonce, str) and bool(nonce) and
                             isinstance(ticks, int) and not isinstance(ticks, bool))
                    if (fresh and previous_signature is not None and
                            signature == previous_signature and stable and
                            nonce != stable[-1][0] and ticks > stable[-1][1]):
                        stable.append((nonce, ticks, candidate))
                        break
                    stable = [(nonce, ticks, candidate)] if fresh else []
                    previous_signature = signature if fresh else None
                    time.sleep(0.5)
                if len(stable) != 2:
                    raise JourneyInconclusive(
                        "single Welcome Continue produced no stable two-frame transition")
                advanced = stable[-1][2]
                (artifacts / "installer-next-stable-1-ui.txt").write_text(
                    stable[0][2].render() + "\n")
                (artifacts / "installer-next-stable-1-ui.json").write_text(
                    json.dumps(stable[0][2].raw, indent=2) + "\n")
                (artifacts / "installer-next-ui.txt").write_text(advanced.render() + "\n")
                (artifacts / "installer-next-ui.json").write_text(
                    json.dumps(advanced.raw, indent=2) + "\n")
                vnc.capture(str(artifacts / "installer-next.png"))
                next_front = advanced.front_window()
                inventory = [{"index": item.index, "type": item.type, "text": item.text,
                              "enabled": item.enabled, "actionable": item.actionable,
                              "liveState": item.live_state, "hidden": item.hidden,
                              "rect": [item.rect.left, item.rect.top,
                                       item.rect.right, item.rect.bottom]}
                             for item in next_front.items]
                next_state = {
                    "windowTitle": next_front.title,
                    "items": inventory,
                    "ui": str(artifacts / "installer-next-ui.txt"),
                    "rawUidump": str(artifacts / "installer-next-ui.json"),
                    "png": str(artifacts / "installer-next.png"),
                    "structurallyDifferentFromWelcome": True,
                    "welcomeSignature": welcome_structure,
                    "postSignature": structure(advanced),
                    "stability": {"intervalSeconds": 0.5,
                                  "nonces": [row[0] for row in stable],
                                  "ticks": [row[1] for row in stable],
                                  "firstRawUidump": str(
                                      artifacts / "installer-next-stable-1-ui.json"),
                                  "consecutiveIdenticalSignatures": True,
                                  "modal": False,
                                  "installerMenuIdentity": True},
                    "actionsAfterCapture": [],
                }
                if select_sequence:
                    popup = [item for item in next_front.items
                             if item.type in ("control", "popupMenu") and
                             item.live_state == "live" and item.actionable is True and item.value == 1 and
                             (item.rect.left, item.rect.top, item.rect.right, item.rect.bottom) ==
                             (199, 194, 379, 214)]
                    actionability = [(item.text, item.actionable, item.live_state)
                                     for item in next_front.items if item.type == "button"]
                    if (len(popup) != 1 or actionability != [
                            ("Options…", True, "live"), ("Go Back", True, "live"),
                            ("Select", True, "live")]):
                        raise JourneyInconclusive(
                            "prepared destination controls differ from 9.2.1 calibration")
                    with Image.open(artifacts / "installer-next.png") as handle:
                        frame = handle.convert("RGB")
                    crop_hashes = {
                        "targetPopup": hashlib.sha256(
                            frame.crop((199, 194, 379, 214)).tobytes()).hexdigest(),
                        "destinationFacts": hashlib.sha256(
                            frame.crop((89, 219, 548, 315)).tobytes()).hexdigest(),
                    }
                    if crop_hashes != {
                            "targetPopup": "1d31a372e327b2f18bc00bfb25ec3bcb53dd1d33e03a617c730575b702131936",
                            "destinationFacts": "3e702a1a4413c36a014bc75aeb6d019f00e48f915918aa112506ce8ef394cb04"}:
                        raise JourneyInconclusive(
                            "prepared destination pixels differ from retained 9.2.1 calibration")
                    if (crop_hashes["targetPopup"] == control_crop_hashes["targetPopup"] or
                            crop_hashes["destinationFacts"] ==
                            control_crop_hashes["destinationFacts"]):
                        raise JourneyInconclusive(
                            "prepared destination pixels do not differ from no-target control")
                    selects = [item for item in next_front.items
                               if item.type == "button" and item.text == "Select" and
                               item.actionable is True and item.live_state == "live" and
                               item.hidden is False]
                    if len(selects) != 1:
                        raise JourneyInconclusive("prepared destination lacks typed live Select")
                    uidump.click_item(vnc, advanced, next_front, text="Select", settle=0.5)
                    selected_signature = structure(advanced)
                    selected_stable = []
                    previous = None
                    deadline = time.monotonic() + 30.0
                    while time.monotonic() < deadline:
                        candidate = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                        candidate_front = candidate.front_window()
                        if candidate.modal_active:
                            persist_abnormal(candidate, "post-Select state became modal")
                        if (candidate_front is None or candidate_front.title != guest.installer_window or
                                not candidate_front.active or not candidate_front.visible or
                                not menu_is_installer(candidate)):
                            persist_abnormal(candidate, "post-Select installer identity changed")
                        signature = structure(candidate)
                        destructive = [item.text for item in candidate_front.items
                                       if item.actionable is True and any(token in item.text.casefold()
                                       for token in ("install", "start", "update", "erase", "initialize"))]
                        if destructive:
                            persist_abnormal(candidate,
                                             f"post-Select exposes destructive actions: {destructive}")
                        go_back = [item for item in candidate_front.items
                                   if item.type == "button" and item.text == "Go Back" and
                                   item.actionable is True and item.live_state == "live" and
                                   item.hidden is False]
                        if len(go_back) != 1:
                            persist_abnormal(candidate,
                                             "post-Select lacks live actionable Go Back")
                        nonce, ticks = candidate.nonce, candidate.raw.get("ticks")
                        fresh = isinstance(nonce, str) and bool(nonce) and isinstance(ticks, int)
                        if (signature != selected_signature and fresh and previous == signature and
                                selected_stable and nonce != selected_stable[-1][0] and
                                ticks > selected_stable[-1][1]):
                            selected_stable.append((nonce, ticks, candidate))
                            break
                        selected_stable = [(nonce, ticks, candidate)] if fresh else []
                        previous = signature if fresh else None
                        time.sleep(0.5)
                    if len(selected_stable) != 2:
                        raise JourneyInconclusive("Select produced no stable two-frame transition")
                    after_select_snap = selected_stable[-1][2]
                    (artifacts / "installer-after-select-stable-1-ui.txt").write_text(
                        selected_stable[0][2].render() + "\n")
                    (artifacts / "installer-after-select-stable-1-ui.json").write_text(
                        json.dumps(selected_stable[0][2].raw, indent=2) + "\n")
                    (artifacts / "installer-after-select-ui.txt").write_text(
                        after_select_snap.render() + "\n")
                    (artifacts / "installer-after-select-ui.json").write_text(
                        json.dumps(after_select_snap.raw, indent=2) + "\n")
                    vnc.capture(str(artifacts / "installer-after-select.png"))
                    next_state["preparedDestinationCalibration"] = {
                        "popupValue": 1, "buttonActionability": actionability,
                        "cropHashes": crop_hashes,
                        "calibratedFacts": ["untitled", "2039 MB", "None Installed",
                                            "263 MB", "enough space"]}
                    next_state["actionsAfterCapture"] = ["Select"]
                    next_state["afterSelect"] = {
                        "ui": str(artifacts / "installer-after-select-ui.txt"),
                        "rawUidump": str(artifacts / "installer-after-select-ui.json"),
                        "png": str(artifacts / "installer-after-select.png"),
                        "nonces": [row[0] for row in selected_stable],
                        "ticks": [row[1] for row in selected_stable],
                        "firstStableRawUidump": str(
                            artifacts / "installer-after-select-stable-1-ui.json"),
                        "postSignature": structure(after_select_snap),
                        "consecutiveIdenticalSignatures": True,
                        "modal": False, "installerMenuIdentity": True,
                        "items": [{"index": item.index, "type": item.type,
                                   "text": item.text, "enabled": item.enabled,
                                   "actionable": item.actionable,
                                   "liveState": item.live_state, "hidden": item.hidden,
                                   "rect": [item.rect.left, item.rect.top,
                                            item.rect.right, item.rect.bottom]}
                                  for item in after_select_snap.front_window().items],
                        "actionsAfterCapture": []}
                    if info_sequence:
                        info_front = after_select_snap.front_window()
                        info_buttons = [(item.text, item.actionable, item.live_state)
                                        for item in info_front.items if item.type == "button"]
                        if info_buttons != [("Save...", True, "live"),
                                            ("Print...", False, "live"),
                                            ("Go Back", True, "live"),
                                            ("Continue", True, "live")]:
                            raise JourneyInconclusive(
                                "Important Information controls differ from calibration")
                        with Image.open(artifacts / "installer-after-select.png") as handle:
                            info_frame = handle.convert("RGB")
                        info_crops = {
                            "header": hashlib.sha256(
                                info_frame.crop((70, 109, 558, 156)).tobytes()).hexdigest(),
                            "page": hashlib.sha256(
                                info_frame.crop((70, 156, 557, 363)).tobytes()).hexdigest(),
                        }
                        if info_crops != {
                                "header": "f839227acaf2831b6b1b36a1350d7ebdc754bb5b0b7be5350f85549f65e9e18b",
                                "page": "a81e83e17fa7c99146d072e614224d19b86b9d222741ebd8b7dbcf62d88d837d"}:
                            raise JourneyInconclusive(
                                "Important Information pixels differ from banked calibration")
                        uidump.click_item(vnc, after_select_snap, info_front,
                                          text="Continue", settle=0.5)
                        banked_info_crops = dict(info_crops)
                        info_stable, previous = [], None
                        info_transients = []
                        def retain_info_transient(snapshot, png_path, reason, ordinal):
                            raw_path = artifacts / \
                                f"installer-after-info-transient-{ordinal}-ui.json"
                            text_path = artifacts / \
                                f"installer-after-info-transient-{ordinal}-ui.txt"
                            retained_png = artifacts / \
                                f"installer-after-info-transient-{ordinal}.png"
                            raw_path.write_text(json.dumps(snapshot.raw, indent=2) + "\n")
                            text_path.write_text(snapshot.render() + "\n")
                            png_path.replace(retained_png)
                            return {"reason": reason, "ordinal": ordinal,
                                "nonce": snapshot.nonce, "ticks": snapshot.raw.get("ticks"),
                                "cropHashes": sample_crops,
                                "rawUidump": str(raw_path), "ui": str(text_path),
                                "png": str(retained_png)}

                        convergence = {"stable": [], "previous": None,
                                       "transients": info_transients}
                        info_samples = {}
                        license_frontier = None
                        sample_ordinal = 0
                        deadline = time.monotonic() + 30.0
                        while time.monotonic() < deadline:
                            candidate = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                            candidate_front = candidate.front_window()
                            sample_ordinal += 1
                            sample_png = artifacts / f"installer-after-info-sample-{sample_ordinal}.png"
                            vnc.capture(str(sample_png))
                            with Image.open(sample_png) as handle:
                                sample_frame = handle.convert("RGB")
                            sample_crops = {
                                "header": hashlib.sha256(sample_frame.crop(
                                    (70, 109, 558, 156)).tobytes()).hexdigest(),
                                "page": hashlib.sha256(sample_frame.crop(
                                    (70, 156, 557, 363)).tobytes()).hexdigest(),
                            }
                            if candidate.modal_active:
                                modal_buttons = sorted(
                                    (item.text, item.actionable, item.live_state, item.hidden)
                                    for item in candidate_front.items if item.type == "button"
                                ) if candidate_front is not None else []
                                if modal_buttons == [("Agree", True, "live", False),
                                                     ("Disagree", True, "live", False)]:
                                    (artifacts / "installer-license-ui.txt").write_text(
                                        candidate.render() + "\n")
                                    (artifacts / "installer-license-ui.json").write_text(
                                        json.dumps(candidate.raw, indent=2) + "\n")
                                    sample_png.replace(artifacts / "installer-license.png")
                                    license_frontier = {
                                        "verdict": "VERIFIED",
                                        "reason": "exact live Agree and Disagree controls",
                                        "controls": modal_buttons,
                                        "cropHashes": sample_crops,
                                        "rawUidump": str(artifacts / "installer-license-ui.json"),
                                        "png": str(artifacts / "installer-license.png"),
                                        "continueActions": 1, "licenseActions": 0,
                                    }
                                    break
                                reason = "post-Info produced unrecognized modal state"
                                persist_abnormal(candidate, reason)
                            finder_event = recent_modal_app_event(
                                boot_log, candidate, expected_app="Finder", expected_modal=0)
                            classification = classify_post_info_sample(
                                candidate, installer_title=guest.installer_window,
                                source_title=guest.source_volume, finder_event=finder_event)
                            if classification == "fatal":
                                persist_abnormal(candidate,
                                    "post-Info sample is outside the measured state set")
                            nonce, ticks = candidate.nonce, candidate.raw.get("ticks")
                            signature = (structure(candidate), sample_crops)
                            if classification == "transient":
                                metadata = retain_info_transient(candidate, sample_png,
                                    "exact banked Finder-volume app switch", sample_ordinal)
                                advance_post_info_convergence(convergence,
                                    classification=classification, nonce=nonce, ticks=ticks,
                                    signature=signature, elapsed=time.monotonic() - (deadline - 30.0),
                                    transient_metadata=metadata)
                                time.sleep(0.5)
                                continue
                            changed = sample_crops != banked_info_crops
                            if not changed:
                                convergence["stable"], convergence["previous"] = [], None
                                time.sleep(0.5)
                                continue
                            info_samples[nonce] = (nonce, ticks, candidate, sample_crops,
                                                   str(sample_png))
                            if advance_post_info_convergence(convergence,
                                    classification="good", nonce=nonce, ticks=ticks,
                                    signature=signature, elapsed=time.monotonic() - (deadline - 30.0),
                                    transient_metadata=None):
                                info_stable = [info_samples[row[0]]
                                               for row in convergence["stable"]]
                                break
                            time.sleep(0.5)
                        if license_frontier is not None:
                            # A license sheet is a verified observation frontier, not
                            # permission to agree. Stop the host process directly: an
                            # authentic guest powerdown would itself require a modal action.
                            proc.terminate()
                            proc.wait(timeout=30.0)
                            iso_after = sha256(iso)
                            clone_post = immutable_file_identity(target)
                            final_layout = inspect_target_layout(target, artifacts)
                            prepared_post = immutable_file_identity(
                                Path(prepared_clone["sourcePath"]))
                            source_unchanged = (
                                prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                                prepared_post["dev"] == prepared_clone["sourceDev"] and
                                prepared_post["ino"] == prepared_clone["sourceIno"] and
                                prepared_post["size"] == prepared_clone["sourceSize"] and
                                prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"] and
                                iso_after == iso_before)
                            if not source_unchanged or final_layout["apm"][1:] != \
                                    prepared_layout["apm"][1:]:
                                raise JourneyError(
                                    "license-frontier cleanup changed immutable source/layout")
                            summaries = [line for line in boot_log.read_text(
                                errors="replace").splitlines()
                                if line.startswith("[ATAPI-SHARED] reads=")]
                            receipt = {
                                "verdict": "INCONCLUSIVE",
                                "scope": "installer-after-info-license-frontier",
                                "guestRelease": "921",
                                "source": {"path": str(iso), "sha256": iso_after,
                                           "unchanged": True},
                                "preparedTarget": {"cloneBinding": prepared_clone,
                                                   "sourceLayout": prepared_layout,
                                                   "postIdentity": prepared_post,
                                                   "sourceUnchanged": True},
                                "targetClone": {"beforeIdentity": prepared_clone,
                                                "afterIdentity": clone_post,
                                                "semanticLayoutPreserved": True,
                                                "stoppedLayout": final_layout},
                                "installerNextState": next_state,
                                "licenseFrontier": license_frontier,
                                "shutdown": {"processStopped": proc.poll() is not None,
                                             "authenticPowerdown": False,
                                             "method": "scoped host cleanup; no modal action"},
                                "installerAtapi": {"bootLog": str(boot_log),
                                                   "summaries": summaries,
                                                   "opticalBootSelection": optical_boot,
                                                   "sysv": sysv},
                                "continueActions": 1, "licenseActions": 0,
                            }
                            receipt_path = artifacts / "inspect-installer-license-frontier.json"
                            receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                            print(f"INCONCLUSIVE: retained authenticated license frontier; "
                                  f"evidence={receipt_path}")
                            return 4
                        if len(info_stable) != 2:
                            raise JourneyInconclusive(
                                "Important Information Continue produced no stable transition")
                        final_info = info_stable[-1][2]
                        for ordinal, row in enumerate(info_stable, 1):
                            (artifacts / f"installer-after-info-stable-{ordinal}-ui.json").write_text(
                                json.dumps(row[2].raw, indent=2) + "\n")
                        (artifacts / "installer-after-info-ui.txt").write_text(
                            final_info.render() + "\n")
                        vnc.capture(str(artifacts / "installer-after-info.png"))
                        next_state["afterInfo"] = {
                            "importantInformationCropHashes": info_crops,
                            "postCropHashes": [row[3] for row in info_stable],
                            "postCropDiffersFromImportantInformation":
                                info_stable[-1][3] != banked_info_crops,
                            "postSignaturesAgree":
                                structure(info_stable[0][2]) == structure(info_stable[1][2]),
                            "postCropHashesAgree": info_stable[0][3] == info_stable[1][3],
                            "discardedTransientSamples": info_transients,
                            "nonces": [row[0] for row in info_stable],
                            "ticks": [row[1] for row in info_stable],
                            "rawUidumps": [str(artifacts /
                                f"installer-after-info-stable-{ordinal}-ui.json")
                                for ordinal in (1, 2)],
                            "png": str(artifacts / "installer-after-info.png"),
                            "continueActions": 1, "licenseActions": 0,
                            "actionsAfterCapture": []}
                        if decision_sequence:
                            license_front = final_info.front_window()
                            license_buttons = [(item.text, item.actionable, item.live_state)
                                               for item in license_front.items
                                               if item.type == "button"]
                            if (license_buttons != [("Save...", True, "live"),
                                                    ("Print...", False, "live"),
                                                    ("Go Back", True, "live"),
                                                    ("Continue", True, "live")] or
                                    info_stable[-1][3] != {
                                        "header": "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
                                        "page": "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11"}):
                                raise JourneyInconclusive(
                                    "Software License Agreement differs from banked calibration")
                            uidump.click_item(vnc, final_info, license_front,
                                              text="Continue", settle=0.5)
                            decision_stable, previous_decision = [], None
                            deadline = time.monotonic() + 30.0
                            while time.monotonic() < deadline:
                                decision = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                                decision_front = decision.front_window()
                                ordinal = len(decision_stable) + 1
                                decision_png = artifacts / \
                                    f"installer-license-decision-sample-{ordinal}.png"
                                vnc.capture(str(decision_png))
                                with Image.open(decision_png) as handle:
                                    decision_frame = handle.convert("RGB")
                                decision_crops = {
                                    "header": hashlib.sha256(decision_frame.crop(
                                        (70, 109, 558, 156)).tobytes()).hexdigest(),
                                    "page": hashlib.sha256(decision_frame.crop(
                                        (70, 156, 557, 363)).tobytes()).hexdigest(),
                                }
                                decision_controls = sorted(
                                    (item.text, item.actionable, item.live_state, item.hidden)
                                    for item in decision_front.items if item.type == "button"
                                ) if decision_front is not None else []
                                signature = (structure(decision), decision.modal_active,
                                             tuple(decision_controls), decision_crops)
                                nonce, ticks = decision.nonce, decision.raw.get("ticks")
                                fresh = (isinstance(nonce, str) and bool(nonce) and
                                         isinstance(ticks, int) and not isinstance(ticks, bool))
                                if (fresh and previous_decision == signature and decision_stable and
                                        nonce != decision_stable[-1][0] and
                                        ticks > decision_stable[-1][1]):
                                    decision_stable.append((nonce, ticks, decision, signature,
                                                            str(decision_png)))
                                    break
                                decision_stable = [(nonce, ticks, decision, signature,
                                                    str(decision_png))] if fresh else []
                                previous_decision = signature if fresh else None
                                time.sleep(0.5)
                            decision_converged = len(decision_stable) == 2
                            if not decision_stable:
                                # Preserve the last bounded observation even when the
                                # UI backend could not publish a fresh nonce/tick pair.
                                decision_stable = [(decision.nonce,
                                    decision.raw.get("ticks"), decision, signature,
                                    str(decision_png))]
                            decision = decision_stable[-1][2]
                            decision_front = decision.front_window()
                            decision_controls = list(decision_stable[-1][3][2])
                            (artifacts / "installer-license-decision-ui.txt").write_text(
                                decision.render() + "\n")
                            (artifacts / "installer-license-decision-ui.json").write_text(
                                json.dumps(decision.raw, indent=2) + "\n")
                            vnc.capture(str(artifacts / "installer-license-decision.png"))
                            exact_dialog = bool(
                                decision_front is not None and decision_front.is_dialog and
                                decision_front.title == "" and decision_front.active and
                                decision_front.visible and
                                (decision_front.struct_bounds.left,
                                 decision_front.struct_bounds.top,
                                 decision_front.struct_bounds.right,
                                 decision_front.struct_bounds.bottom) == (129, 166, 510, 333))
                            default_agree = bool(decision_front is not None and
                                [(item.index, item.text) for item in decision_front.items
                                 if item.is_default] == [(1, "Agree")])
                            background = [window for window in decision.windows
                                          if window.title == guest.installer_window and
                                          window.visible and not window.active and
                                          not window.is_dialog]
                            background_disabled = (len(background) == 1 and
                                not any(item.actionable is True
                                        for item in background[0].items))
                            app_modal_event = recent_modal_app_event(boot_log, decision)
                            exact_controls = decision_controls == [
                                ("Agree", True, "live", False),
                                ("Disagree", True, "live", False)]
                            aggregate_modal = decision.modal_active
                            nested_modal = (exact_dialog and default_agree and exact_controls and
                                            background_disabled and
                                            app_modal_event is not None and
                                            menu_is_installer(decision))
                            verified_decision = (decision_converged and exact_controls and
                                                 (aggregate_modal or nested_modal))
                            for ordinal, row in enumerate(decision_stable, 1):
                                (artifacts /
                                 f"installer-license-decision-stable-{ordinal}-ui.json").write_text(
                                    json.dumps(row[2].raw, indent=2) + "\n")
                            frontier = {
                                "verdict": "VERIFIED" if verified_decision else "INCONCLUSIVE",
                                "modal": decision.modal_active,
                                "controls": decision_controls,
                                "modalMethods": {
                                    "aggregateModalActive": aggregate_modal,
                                    "frontWindow": {
                                        "ptr": vm_gate.window_ptr(decision, decision_front)
                                        if decision_front is not None else None,
                                        "blankTitleDialogActiveVisible": exact_dialog,
                                        "defaultItem1Agree": default_agree,
                                    },
                                    "backgroundInstallerDisabled": background_disabled,
                                    "bootLogAppEvent": app_modal_event,
                                    "nestedCorroboration": nested_modal,
                                    "observerDisagreement": bool(
                                        nested_modal and not aggregate_modal),
                                },
                                "rawUidump": str(
                                    artifacts / "installer-license-decision-ui.json"),
                                "png": str(artifacts / "installer-license-decision.png"),
                                "nonces": [row[0] for row in decision_stable],
                                "ticks": [row[1] for row in decision_stable],
                                "cropHashes": decision_stable[-1][3][3],
                                "consecutiveIdenticalState": decision_converged,
                                "licenseContinueActions": 1,
                                "agreeActions": 0, "disagreeActions": 0,
                            }
                            if held_decision is not None and verified_decision:
                                initial_welcome_ptr = vm_gate.window_ptr(first_installer, front)
                                initial_welcome_crops = held_frame_crops(
                                    artifacts / "installer-first.png")
                                if (held_decision == "Disagree" and not exact_921_welcome(
                                        first_installer,
                                        installer_title=guest.installer_window,
                                        expected_parent_ptr=initial_welcome_ptr,
                                        actual_parent_ptr=initial_welcome_ptr,
                                        crop_hashes=initial_welcome_crops,
                                        installer_menu=menu_is_installer(first_installer))):
                                    raise JourneyInconclusive(
                                        "same-run initial Welcome differs from Disagree calibration")
                                # Moving the host cursor can advance the guest event loop.  Settle
                                # first, then reacquire and authenticate the exact dialog which the
                                # down/up pair will target; stale pre-move geometry is not authority.
                                candidate = uidump.find_item(
                                    decision_front, type="button", text=held_decision)
                                vnc.move(*candidate.rect.center, settle=3.0)
                                press_state = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                                press_front = press_state.front_window()
                                press_controls = (sorted((item.index, item.text, item.enabled,
                                                          item.actionable, item.live_state,
                                                          item.hidden,
                                                          (item.rect.left, item.rect.top,
                                                           item.rect.right, item.rect.bottom))
                                                         for item in press_front.items
                                                         if item.type == "button")
                                                  if press_front is not None else [])
                                # The pointer settle is deliberately three seconds, and the
                                # unchanged guest dialog need not republish its APP record during
                                # that interval.  Use the same bounded 300-tick reacquisition
                                # window as the Start prepress check; pointer/app/modal identity
                                # below still prevents an old or different dialog authorizing it.
                                press_event = recent_modal_app_event(
                                    boot_log, press_state, expected_app="Mac OS Install",
                                    expected_modal=1, max_age_ticks=300)
                                # Retain the observation before deciding whether it authorizes an
                                # action.  A failed gate must remain measurable, while these bytes
                                # themselves grant no click authority.
                                press_raw = artifacts / \
                                    f"installer-held-{held_decision.casefold()}-pre-ui.json"
                                press_png = artifacts / \
                                    f"installer-held-{held_decision.casefold()}-pre.png"
                                press_raw.write_text(json.dumps(press_state.raw, indent=2) + "\n")
                                vnc.capture(str(press_png))
                                expected_bounds = (129, 166, 510, 333)
                                expected_item = ((1, (411, 297, 491, 317))
                                    if held_decision == "Agree"
                                    else (2, (319, 297, 399, 317)))
                                press_default = [(item.index, item.text)
                                    for item in press_front.items if item.is_default] \
                                    if press_front is not None else []
                                exact_press = bool(
                                    press_front is not None and press_front.is_dialog and
                                    press_front.title == "" and press_front.active and
                                    press_front.visible and
                                    vm_gate.window_ptr(press_state, press_front) ==
                                        vm_gate.window_ptr(decision, decision_front) and
                                    (press_front.struct_bounds.left,
                                     press_front.struct_bounds.top,
                                     press_front.struct_bounds.right,
                                     press_front.struct_bounds.bottom) == expected_bounds and
                                    press_controls == [
                                        (1, "Agree", True, True, "live", False,
                                         (411, 297, 491, 317)),
                                        (2, "Disagree", True, True, "live", False,
                                         (319, 297, 399, 317))] and
                                    press_default == [(1, "Agree")] and
                                    press_event is not None)
                                if not exact_press or not press_state.clickable(press_front):
                                    raise JourneyInconclusive(
                                        "license decision changed during pre-press settle")
                                held_item = uidump.find_item(
                                    press_front, type="button", text=held_decision)
                                if (not held_item.enabled or held_item.hidden or
                                        held_item.actionable is not True or
                                        held_item.live_state != "live" or
                                        held_item.rect != candidate.rect or
                                        (held_item.index, (held_item.rect.left,
                                         held_item.rect.top, held_item.rect.right,
                                         held_item.rect.bottom)) != expected_item):
                                    raise JourneyInconclusive(
                                        f"fresh {held_decision} item is not exact/live/actionable")
                                press_crops = held_frame_crops(press_png)
                                held_png = artifacts / \
                                    f"installer-held-{held_decision.casefold()}.png"
                                # Use the project-local classic-loop primitive: one down,
                                # a measured 0.35 s hold across multiple guest polls, one up.
                                vnc.held_click_capture(*held_item.rect.center, str(held_png),
                                                       settle=0.0, hold=0.35)
                                held_crops = held_frame_crops(held_png)
                                decision_ptr = vm_gate.window_ptr(press_state, press_front)
                                observed = []
                                convergence = {"rows": [], "previous": None}
                                unchanged = []
                                unexpected_sample = None
                                observation_failure = None
                                post_capture_ordinal = 0
                                deadline = time.monotonic() + 10.0
                                while time.monotonic() < deadline:
                                    post = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                                    post_front = post.front_window()
                                    post_ptr = (vm_gate.window_ptr(post, post_front)
                                                if post_front is not None else None)
                                    if post_ptr == decision_ptr:
                                        ordinal = "first" if not unchanged else "last"
                                        unchanged_png = artifacts / (
                                            f"installer-held-{held_decision.casefold()}-unchanged-"
                                            f"{ordinal}.png")
                                        unchanged_raw = artifacts / (
                                            f"installer-held-{held_decision.casefold()}-unchanged-"
                                            f"{ordinal}-ui.json")
                                        unchanged_raw.write_text(
                                            json.dumps(post.raw, indent=2) + "\n")
                                        vnc.capture(str(unchanged_png))
                                        unchanged_crops = held_frame_crops(unchanged_png)
                                        unchanged_sample = {"ordinal": ordinal,
                                            "rawUidump": str(unchanged_raw),
                                            "png": str(unchanged_png),
                                            "nonce": post.nonce,
                                            "ticks": post.raw.get("ticks"),
                                            "cropHashes": unchanged_crops,
                                            "appEvent": recent_modal_app_event(boot_log, post)}
                                        if not unchanged:
                                            unchanged.append(unchanged_sample)
                                        elif len(unchanged) == 1:
                                            unchanged.append(unchanged_sample)
                                        else:
                                            unchanged[-1] = unchanged_sample
                                        time.sleep(0.25)
                                        continue
                                    if (post.modal_active or post_front is None or
                                            post_front.is_dialog or
                                            post_front.title != guest.installer_window or
                                            not post_front.active or not post_front.visible or
                                            not menu_is_installer(post)):
                                        unexpected_png = artifacts / (
                                            f"installer-held-{held_decision.casefold()}-unexpected.png")
                                        unexpected_raw = artifacts / (
                                            f"installer-held-{held_decision.casefold()}-unexpected-ui.json")
                                        unexpected_raw.write_text(
                                            json.dumps(post.raw, indent=2) + "\n")
                                        vnc.capture(str(unexpected_png))
                                        unexpected_sample = {"rawUidump": str(unexpected_raw),
                                            "png": str(unexpected_png), "nonce": post.nonce,
                                            "ticks": post.raw.get("ticks"),
                                            "cropHashes": held_frame_crops(unexpected_png),
                                            "appEvent": recent_modal_app_event(boot_log, post)}
                                        observation_failure = (
                                            f"held {held_decision} produced unexpected front state")
                                        break
                                    post_capture_ordinal += 1
                                    sample_png = artifacts / (
                                        f"installer-held-{held_decision.casefold()}-post-"
                                        f"{post_capture_ordinal}.png")
                                    vnc.capture(str(sample_png))
                                    crops = held_frame_crops(sample_png)
                                    # The Welcome-only crop strengthens the Disagree control; keep
                                    # Agree's existing header/page convergence semantics unchanged.
                                    signature_crops = (crops if held_decision == "Disagree" else
                                        {key: crops[key] for key in ("header", "page")})
                                    signature = (structure(post), signature_crops)
                                    nonce, ticks = post.nonce, post.raw.get("ticks")
                                    fresh = (isinstance(nonce, str) and bool(nonce) and
                                             isinstance(ticks, int) and not isinstance(ticks, bool))
                                    sample = (nonce, ticks, post, crops, str(sample_png))
                                    if fresh and advance_held_post_convergence(
                                            convergence, nonce=nonce, ticks=ticks,
                                            signature=signature, sample=sample):
                                        observed = convergence["rows"]
                                        break
                                    observed = convergence["rows"] if fresh else []
                                    if not fresh:
                                        convergence = {"rows": [], "previous": None}
                                    time.sleep(0.25)
                                immutable_admissions = (
                                    (args.no_target_control_receipt, control_receipt_identity),
                                    (args.no_target_control_png, control_png_identity),
                                    (args.after_select_receipt, after_select_receipt_identity),
                                    (args.after_select_png, after_select_png_identity),
                                    (args.after_info_receipt, after_info_receipt_identity),
                                    (args.after_info_png, after_info_png_identity),
                                    (args.license_decision_receipt, decision_receipt_identity),
                                    (args.license_decision_png, decision_png_identity),
                                )
                                if any(immutable_file_identity(path) != identity
                                       for path, identity in immutable_admissions):
                                    raise JourneyError(
                                        "held decision admission artifact changed during run")
                                stable_wrong_samples = []
                                stable_bound_samples = []
                                license_crops = {
                                    "header": "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
                                    "page": "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11"}
                                if len(observed) == 2:
                                    for stable_ordinal, row in enumerate(observed, 1):
                                        stable_raw = artifacts / (
                                            f"installer-held-{held_decision.casefold()}-stable-"
                                            f"{stable_ordinal}-ui.json")
                                        stable_raw.write_text(
                                            json.dumps(row[2].raw, indent=2) + "\n")
                                        bound = bind_held_frame(
                                            stable_raw, Path(row[4]), row[3])
                                        bound.update({"ordinal": stable_ordinal,
                                                      "nonce": row[0], "ticks": row[1]})
                                        stable_bound_samples.append(bound)
                                    stable_post = observed[-1][2]
                                    stable_modal_zero = recent_modal_app_event(
                                        boot_log, stable_post, expected_modal=0)
                                    disagree_exact = all(exact_921_welcome(
                                        row[2], installer_title=guest.installer_window,
                                        expected_parent_ptr=initial_welcome_ptr,
                                        actual_parent_ptr=vm_gate.window_ptr(
                                            row[2], row[2].front_window()),
                                        crop_hashes=row[3],
                                        installer_menu=menu_is_installer(row[2]))
                                        for row in observed)
                                    wrong_reason = held_decision_failure_reason(
                                        held_decision, modal_zero=stable_modal_zero is not None,
                                        crop_hashes=observed[-1][3],
                                        disagree_welcome_exact=disagree_exact)
                                    if wrong_reason is not None:
                                        for ordinal, row in enumerate(observed, 1):
                                            raw_path = artifacts / (
                                                f"installer-held-{held_decision.casefold()}-post-"
                                                f"{ordinal}-ui.json")
                                            raw_path.write_text(
                                                json.dumps(row[2].raw, indent=2) + "\n")
                                            stable_wrong_samples.append({
                                                "ordinal": ordinal, "rawUidump": str(raw_path),
                                                "png": row[4], "nonce": row[0], "ticks": row[1],
                                                "cropHashes": row[3],
                                                "appEvent": recent_modal_app_event(
                                                    boot_log, row[2], expected_modal=0)})
                                        observation_failure = wrong_reason
                                        observed = []
                                if len(observed) != 2:
                                    # A still-live decision dialog makes SIGUSR1 unsafe: the guest
                                    # shutdown path could activate its default Agree button. Kill
                                    # only this lease-owned wrapper and retain stopped-disk truth.
                                    proc.terminate()
                                    proc.wait(timeout=30.0)
                                    iso_after = sha256(iso)
                                    clone_post = immutable_file_identity(target)
                                    final_layout = inspect_target_layout(target, artifacts)
                                    prepared_post = immutable_file_identity(
                                        Path(prepared_clone["sourcePath"]))
                                    source_unchanged = (
                                        iso_after == iso_before and
                                        prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                                        prepared_post["dev"] == prepared_clone["sourceDev"] and
                                        prepared_post["ino"] == prepared_clone["sourceIno"] and
                                        prepared_post["size"] == prepared_clone["sourceSize"] and
                                        prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"])
                                    if (not source_unchanged or final_layout["apm"][1:] !=
                                            prepared_layout["apm"][1:]):
                                        raise JourneyError(
                                            "held decision cleanup changed immutable source/layout")
                                    final_text = boot_log.read_text(errors="replace")
                                    usb_after = parse_usb_button_transitions(final_text)
                                    usb_delta = validate_single_usb_button_transition(
                                        decision_usb_before, usb_after)
                                    baseline_validation = validate_owned_usb_baseline(
                                        run_usb_baseline_path,
                                        run_usb_baseline["ownedIdentity"],
                                        EXACT_ZERO_ACTION_USB)
                                    timeout_receipt = {
                                        "verdict": "INCONCLUSIVE",
                                        "scope": f"installer-held-{held_decision.casefold()}-diagnostic",
                                        "reason": observation_failure or
                                            "decision dialog unchanged through bounded observation",
                                        "guestRelease": "921",
                                        "source": {"sha256": iso_after,
                                                   "unchanged": source_unchanged},
                                        "preDecision": {"dialogPtr": decision_ptr,
                                            "rawUidump": str(press_raw), "png": str(press_png),
                                            "nonce": press_state.nonce,
                                            "ticks": press_state.raw.get("ticks"),
                                            "cropHashes": press_crops,
                                            "appEvent": press_event},
                                        "heldFrame": {"png": str(held_png),
                                            "cropHashes": held_crops,
                                            "pressedVisualVerdict": "INCONCLUSIVE",
                                            "reason": "no calibrated pressed-pixel predicate",
                                            "center": list(held_item.rect.center),
                                            "settleSeconds": 0.0, "holdSeconds": 0.35},
                                        "unchangedDecision": retained_sample_truth(unchanged),
                                        "unexpectedPostState": unexpected_sample,
                                        "stableWrongPostState": stable_wrong_samples,
                                        "stableBoundPostState": stable_bound_samples,
                                        "actions": {"agree": 1 if held_decision == "Agree" else 0,
                                            "disagree": 1 if held_decision == "Disagree" else 0,
                                            "startOrInstall": 0, "retries": 0},
                                        "usbButtonTransitions": {"baselineProvenance": run_usb_baseline,
                                            "baselineValidation": baseline_validation,
                                            "before": decision_usb_before, "after": usb_after,
                                            "delta": usb_delta},
                                        "heldDisagreeControlAdmission": (
                                            {**disagree_control_provenance,
                                             "postCleanupValidation": ("VERIFIED" if
                                                recheck_owned_control_bundle(
                                                    disagree_control_provenance) else "INVALID")}
                                            if held_agree else None),
                                        "preparedTarget": {"sourceUnchanged": source_unchanged,
                                            "sourceIdentity": prepared_post},
                                        "targetClone": {"afterIdentity": clone_post,
                                            "semanticLayoutPreserved": True,
                                            "stoppedLayout": final_layout},
                                        "shutdown": {"authenticPowerdown": False,
                                            "processStopped": proc.poll() is not None,
                                            "dumpDone": "[DUMP-DONE]" in final_text,
                                            "method": "lease-scoped wrapper termination"}}
                                    receipt_path = artifacts / (
                                        f"inspect-installer-held-{held_decision.casefold()}.json")
                                    receipt_path.write_text(
                                        json.dumps(timeout_receipt, indent=2) + "\n")
                                    print(f"INCONCLUSIVE: retained held {held_decision} timeout; "
                                          f"evidence={receipt_path}")
                                    return 4
                                post = observed[-1][2]
                                post_front = post.front_window()
                                modal_zero = recent_modal_app_event(
                                    boot_log, post, expected_modal=0)
                                inventory = [{"index": item.index, "type": item.type,
                                              "text": item.text, "enabled": item.enabled,
                                              "actionable": item.actionable,
                                              "liveState": item.live_state, "hidden": item.hidden,
                                              "rect": [item.rect.left, item.rect.top,
                                                       item.rect.right, item.rect.bottom]}
                                             for item in post_front.items]
                                for ordinal, row in enumerate(observed, 1):
                                    (artifacts / f"installer-held-{held_decision.casefold()}-post-"
                                     f"{ordinal}-ui.json").write_text(
                                        json.dumps(row[2].raw, indent=2) + "\n")
                                immutable_admissions = (
                                    (args.no_target_control_receipt, control_receipt_identity),
                                    (args.no_target_control_png, control_png_identity),
                                    (args.after_select_receipt, after_select_receipt_identity),
                                    (args.after_select_png, after_select_png_identity),
                                    (args.after_info_receipt, after_info_receipt_identity),
                                    (args.after_info_png, after_info_png_identity),
                                    (args.license_decision_receipt, decision_receipt_identity),
                                    (args.license_decision_png, decision_png_identity),
                                )
                                if any(immutable_file_identity(path) != identity
                                       for path, identity in immutable_admissions):
                                    raise JourneyError(
                                        "held decision admission artifact changed during run")
                                if start_copy:
                                    result = observe_one_start_copy(
                                        vnc, ui, proc, artifacts, boot_log, observed,
                                        prestart_calibration_provenance,
                                        observation_seconds=(105.0 if start_observer else 60.0),
                                        one_start_provenance=one_start_provenance,
                                        copy_sheet_provenance=copy_sheet_provenance,
                                        stage_transition_provenance=stage_transition_provenance,
                                        stopped_target=target)
                                    iso_after = sha256(iso)
                                    prepared_post = immutable_file_identity(
                                        Path(prepared_clone["sourcePath"]))
                                    source_unchanged = (
                                        iso_after == iso_before and
                                        prepared_post["sha256"] ==
                                            prepared_clone["sourceSha256"] and
                                        prepared_post["dev"] == prepared_clone["sourceDev"] and
                                        prepared_post["ino"] == prepared_clone["sourceIno"] and
                                        prepared_post["size"] == prepared_clone["sourceSize"] and
                                        prepared_post["mtimeNs"] ==
                                            prepared_clone["sourceMtimeNs"])
                                    if not source_unchanged:
                                        raise JourneyError(
                                            "one-Start discovery changed immutable source media")
                                    result.update({"guestRelease": "921",
                                        "source": {"sha256": iso_after, "unchanged": True},
                                        "preparedTarget": {"sourceIdentity": prepared_post,
                                                           "sourceUnchanged": True},
                                        "targetClone": {"afterIdentity":
                                            immutable_file_identity(target)}})
                                    receipt_path = artifacts / ("inspect-installer-"
                                        "one-start-observer.json" if start_observer else
                                        "inspect-installer-one-start-copy.json")
                                    receipt_path.write_text(json.dumps(result, indent=2) + "\n")
                                    print("INCONCLUSIVE: retained one-Start copy frontier; "
                                          f"evidence={receipt_path}")
                                    return 4
                                stop(proc, boot_log=boot_log)
                                atapi = authenticate_stopped_shutdown(
                                    proc, boot_log, f"9.2.1 held {held_decision} diagnostic",
                                    iso_free=False)
                                iso_after = sha256(iso)
                                clone_post = immutable_file_identity(target)
                                final_layout = inspect_target_layout(target, artifacts)
                                prepared_post = immutable_file_identity(
                                    Path(prepared_clone["sourcePath"]))
                                source_unchanged = (
                                    iso_after == iso_before and
                                    prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                                    prepared_post["dev"] == prepared_clone["sourceDev"] and
                                    prepared_post["ino"] == prepared_clone["sourceIno"] and
                                    prepared_post["size"] == prepared_clone["sourceSize"] and
                                    prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"])
                                if (not source_unchanged or final_layout["apm"][1:] !=
                                        prepared_layout["apm"][1:]):
                                    raise JourneyError(
                                        "held decision diagnostic changed immutable source/layout")
                                final_log = boot_log.read_text(errors="replace")
                                usb_after = parse_usb_button_transitions(final_log)
                                usb_delta = validate_single_usb_button_transition(
                                    decision_usb_before, usb_after)
                                baseline_validation = validate_owned_usb_baseline(
                                    run_usb_baseline_path,
                                    run_usb_baseline["ownedIdentity"],
                                    EXACT_ZERO_ACTION_USB)
                                control_validation = ("VERIFIED" if not held_agree or
                                    recheck_owned_control_bundle(disagree_control_provenance)
                                    else "INVALID")
                                nested_verdict = (("VERIFIED_CONTROL"
                                    if held_decision == "Disagree" else "CANDIDATE")
                                    if baseline_validation["status"] == "VERIFIED" and
                                       control_validation == "VERIFIED"
                                    else "INCONCLUSIVE")
                                receipt = {
                                    "verdict": "INCONCLUSIVE",
                                    "scope": f"installer-held-{held_decision.casefold()}-diagnostic",
                                    "guestRelease": "921",
                                    "source": {"sha256": iso_after, "unchanged": True},
                                    "welcomeControlAdmission": {
                                        "parentPtr": initial_welcome_ptr,
                                        "rawUidump": str(artifacts / "installer-first-ui.json"),
                                        "png": str(artifacts / "installer-first.png"),
                                        "cropHashes": initial_welcome_crops},
                                    "preDecision": {"rawUidump": str(artifacts /
                                        f"installer-held-{held_decision.casefold()}-pre-ui.json"),
                                        "png": str(press_png),
                                        "dialogPtr": decision_ptr,
                                        "controls": press_controls,
                                        "nonce": press_state.nonce,
                                        "ticks": press_state.raw.get("ticks"),
                                        "cropHashes": press_crops,
                                        "appEvent": press_event},
                                    "heldFrame": {"png": str(held_png),
                                                  "cropHashes": held_crops,
                                                  "pressedVisualVerdict": "INCONCLUSIVE",
                                                  "reason": "no calibrated pressed-pixel predicate",
                                                  "center": list(held_item.rect.center),
                                                  "settleSeconds": 0.0, "holdSeconds": 0.35},
                                    "postDecision": {"verdict": nested_verdict,
                                        "dialogPtrDisappeared": True,
                                        "nonces": [row[0] for row in observed],
                                        "ticks": [row[1] for row in observed],
                                        "cropHashes": [row[3] for row in observed],
                                        "boundFrames": stable_bound_samples,
                                        "modalZeroAppEvent": modal_zero,
                                        "inventory": inventory},
                                    "actions": {"agree": 1 if held_decision == "Agree" else 0,
                                                "disagree": 1 if held_decision == "Disagree" else 0,
                                                "startOrInstall": 0, "retries": 0},
                                    "usbButtonTransitions": {"baselineProvenance": run_usb_baseline,
                                        "baselineValidation": baseline_validation,
                                        "before": decision_usb_before, "after": usb_after,
                                        "delta": usb_delta},
                                    "heldDisagreeControlAdmission": (
                                        {**disagree_control_provenance,
                                         "postCleanupValidation": control_validation}
                                        if held_agree else None),
                                    "preparedTarget": {"sourceUnchanged": source_unchanged,
                                                       "sourceIdentity": prepared_post},
                                    "targetClone": {"afterIdentity": clone_post,
                                                    "semanticLayoutPreserved": True,
                                                    "stoppedLayout": final_layout},
                                    "shutdown": {"authenticPowerdown": True,
                                                 "processStopped": True, "dumpDone": True},
                                    "installerAtapi": atapi,
                                }
                                receipt_path = artifacts / \
                                    f"inspect-installer-held-{held_decision.casefold()}.json"
                                receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                                print(f"INCONCLUSIVE: retained held {held_decision} diagnostic; "
                                      f"evidence={receipt_path}")
                                return 4
                            if after_agree and verified_decision:
                                uidump.click_item(vnc, decision, decision_front,
                                                  text="Agree", settle=0.5)
                                post_stable, previous_post = [], None
                                deadline = time.monotonic() + 30.0
                                while time.monotonic() < deadline:
                                    post = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                                    post_front = post.front_window()
                                    sample = artifacts / \
                                        f"installer-after-agree-sample-{len(post_stable) + 1}.png"
                                    vnc.capture(str(sample))
                                    with Image.open(sample) as handle:
                                        post_frame = handle.convert("RGB")
                                    post_crops = {
                                        "header": hashlib.sha256(post_frame.crop(
                                            (70, 109, 558, 156)).tobytes()).hexdigest(),
                                        "page": hashlib.sha256(post_frame.crop(
                                            (70, 156, 557, 363)).tobytes()).hexdigest(),
                                    }
                                    if (post.modal_active or post_front is None or
                                            post_front.is_dialog or
                                            post_front.title != guest.installer_window or
                                            not post_front.active or not post_front.visible or
                                            not menu_is_installer(post)):
                                        (artifacts / "installer-after-agree-abnormal-ui.json").write_text(
                                            json.dumps(post.raw, indent=2) + "\n")
                                        (artifacts / "installer-after-agree-abnormal-ui.txt").write_text(
                                            post.render() + "\n")
                                        sample.replace(
                                            artifacts / "installer-after-agree-abnormal.png")
                                        raise JourneyInconclusive(
                                            "Agree did not expose exact nonmodal installer parent")
                                    signature = (structure(post), post_crops)
                                    nonce, ticks = post.nonce, post.raw.get("ticks")
                                    fresh = (isinstance(nonce, str) and bool(nonce) and
                                             isinstance(ticks, int) and not isinstance(ticks, bool))
                                    if (fresh and previous_post == signature and post_stable and
                                            nonce != post_stable[-1][0] and
                                            ticks > post_stable[-1][1]):
                                        post_stable.append((nonce, ticks, post, signature))
                                        break
                                    post_stable = [(nonce, ticks, post, signature)] if fresh else []
                                    previous_post = signature if fresh else None
                                    time.sleep(0.5)
                                if len(post_stable) != 2:
                                    raise JourneyInconclusive(
                                        "Agree produced no stable nonmodal installer state")
                                post = post_stable[-1][2]
                                post_front = post.front_window()
                                post_event = recent_modal_app_event(
                                    boot_log, post, expected_modal=0)
                                if post_event is None:
                                    raise JourneyInconclusive(
                                        "post-Agree parent lacks pointer-correlated modal=0 APP event")
                                post_crop_hashes = [row[3][1] for row in post_stable]
                                if (post_crop_hashes[0] != post_crop_hashes[1] or
                                        post_crop_hashes[-1] in ({
                                            "header": "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
                                            "page": "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11"}, {
                                            "header": "f20ac6806fa155dcb1e5cb1eb7786ced275e4749f469b3c913023f4785e580a0",
                                            "page": "7ddcbdd6252d7ae3b489a75a229f05ea31743636f9b4a06e0b79f7201f16196c"})):
                                    raise JourneyInconclusive(
                                        "post-Agree pixels did not leave license page/decision overlay")
                                go_back = [item for item in post_front.items
                                           if item.type == "button" and item.text == "Go Back" and
                                           item.actionable is True and item.live_state == "live" and
                                           item.hidden is False]
                                candidates = [item for item in post_front.items
                                              if item.type == "button" and
                                              item.actionable is True and
                                              item.live_state == "live" and not item.hidden and
                                              any(token in item.text.casefold()
                                                  for token in ("start", "install"))]
                                forward_controls = [item for item in post_front.items
                                                    if item.actionable is True and any(
                                                        token in item.text.casefold()
                                                        for token in ("start", "install"))]
                                forbidden = [item.text for item in post_front.items
                                             if item.actionable is True and any(
                                                 token in item.text.casefold() for token in
                                                 ("update", "erase", "initialize", "agree",
                                                  "disagree"))]
                                agree_disagree = [item.text for item in post_front.items
                                                  if item.text in ("Agree", "Disagree")]
                                if (len(go_back) != 1 or len(candidates) != 1 or
                                        forward_controls != candidates or forbidden or
                                        agree_disagree):
                                    raise JourneyInconclusive(
                                        "post-Agree controls do not form one bounded pre-Start candidate")
                                candidate = candidates[0]
                                inventory = [{"index": item.index, "type": item.type,
                                              "text": item.text,
                                              "actionable": item.actionable,
                                              "liveState": item.live_state,
                                              "hidden": item.hidden}
                                             for item in post_front.items]
                                for ordinal, row in enumerate(post_stable, 1):
                                    (artifacts /
                                     f"installer-after-agree-stable-{ordinal}-ui.json").write_text(
                                        json.dumps(row[2].raw, indent=2) + "\n")
                                (artifacts / "installer-after-agree-ui.txt").write_text(
                                    post.render() + "\n")
                                (artifacts / "installer-after-agree-ui.json").write_text(
                                    json.dumps(post.raw, indent=2) + "\n")
                                vnc.capture(str(artifacts / "installer-after-agree.png"))
                                stop(proc, boot_log=boot_log)
                                atapi = authenticate_stopped_shutdown(
                                    proc, boot_log, "9.2.1 after-Agree inspection",
                                    iso_free=False)
                                iso_after = sha256(iso)
                                clone_post = immutable_file_identity(target)
                                final_layout = inspect_target_layout(target, artifacts)
                                prepared_post = immutable_file_identity(
                                    Path(prepared_clone["sourcePath"]))
                                source_unchanged = (
                                    iso_after == iso_before and
                                    prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                                    prepared_post["dev"] == prepared_clone["sourceDev"] and
                                    prepared_post["ino"] == prepared_clone["sourceIno"] and
                                    prepared_post["size"] == prepared_clone["sourceSize"] and
                                    prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"])
                                if (not source_unchanged or final_layout["apm"][1:] !=
                                        prepared_layout["apm"][1:]):
                                    raise JourneyError(
                                        "after-Agree run changed immutable source/layout")
                                immutable_admissions = (
                                    (args.no_target_control_receipt, control_receipt_identity),
                                    (args.no_target_control_png, control_png_identity),
                                    (args.after_select_receipt, after_select_receipt_identity),
                                    (args.after_select_png, after_select_png_identity),
                                    (args.after_info_receipt, after_info_receipt_identity),
                                    (args.after_info_png, after_info_png_identity),
                                    (args.license_decision_receipt, decision_receipt_identity),
                                    (args.license_decision_png, decision_png_identity),
                                )
                                if any(immutable_file_identity(path) != identity
                                       for path, identity in immutable_admissions):
                                    raise JourneyError(
                                        "after-Agree admission artifact changed during treatment")
                                receipt = {
                                    "verdict": "INCONCLUSIVE",
                                    "scope": "installer-after-agree-inspection",
                                    "guestRelease": "921",
                                    "source": {"path": str(iso), "sha256": iso_after,
                                               "unchanged": True},
                                    "licenseDecisionAdmission": {
                                        "receiptIdentity": decision_receipt_identity,
                                        "pngIdentity": decision_png_identity,
                                        "nestedVerdict": decision_receipt[
                                            "licenseDecisionFrontier"]["verdict"]},
                                    "priorAdmissions": {
                                        "noTargetControl": [control_receipt_identity,
                                                            control_png_identity],
                                        "afterSelect": [after_select_receipt_identity,
                                                        after_select_png_identity],
                                        "afterInfo": [after_info_receipt_identity,
                                                      after_info_png_identity],
                                    },
                                    "reproducedDecision": frontier,
                                    "afterAgree": {
                                        "inventory": inventory,
                                        "nonces": [row[0] for row in post_stable],
                                        "ticks": [row[1] for row in post_stable],
                                        "cropHashes": post_crop_hashes,
                                        "latestModalZeroAppEvent": post_event,
                                        "preStartFrontier": {
                                            "verdict": "CANDIDATE",
                                            "label": candidate.text,
                                            "rect": [candidate.rect.left, candidate.rect.top,
                                                     candidate.rect.right, candidate.rect.bottom],
                                            "cropHashes": post_crop_hashes[-1],
                                            "reason": "forward label/pixels are not calibrated"},
                                        "agreeActions": 1, "disagreeActions": 0,
                                        "startOrInstallActions": 0},
                                    "preparedTarget": {"cloneBinding": prepared_clone,
                                                       "sourceLayout": prepared_layout,
                                                       "postIdentity": prepared_post,
                                                       "sourceUnchanged": True},
                                    "targetClone": {"afterIdentity": clone_post,
                                                    "semanticLayoutPreserved": True,
                                                    "stoppedLayout": final_layout},
                                    "shutdown": {"processStopped": True,
                                                 "authenticPowerdown": True,
                                                 "dumpDone": True},
                                    "installerAtapi": atapi,
                                }
                                receipt_path = artifacts / "inspect-installer-after-agree.json"
                                receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                                print(f"INCONCLUSIVE: retained bounded pre-Start candidate; "
                                      f"evidence={receipt_path}")
                                return 4
                            immutable_admissions = (
                                (args.no_target_control_receipt, control_receipt_identity),
                                (args.no_target_control_png, control_png_identity),
                                (args.after_select_receipt, after_select_receipt_identity),
                                (args.after_select_png, after_select_png_identity),
                                (args.after_info_receipt, after_info_receipt_identity),
                                (args.after_info_png, after_info_png_identity),
                            )
                            if any(immutable_file_identity(path) != identity
                                   for path, identity in immutable_admissions):
                                raise JourneyError(
                                    "license-decision admission artifact changed during treatment")
                            proc.terminate()
                            proc.wait(timeout=30.0)
                            iso_after = sha256(iso)
                            clone_post = immutable_file_identity(target)
                            final_layout = inspect_target_layout(target, artifacts)
                            prepared_post = immutable_file_identity(
                                Path(prepared_clone["sourcePath"]))
                            source_unchanged = (
                                prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                                prepared_post["dev"] == prepared_clone["sourceDev"] and
                                prepared_post["ino"] == prepared_clone["sourceIno"] and
                                prepared_post["size"] == prepared_clone["sourceSize"] and
                                prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"] and
                                iso_after == iso_before)
                            if not source_unchanged or final_layout["apm"][1:] != \
                                    prepared_layout["apm"][1:]:
                                raise JourneyError(
                                    "license-decision cleanup changed immutable source/layout")
                            summaries = [line for line in boot_log.read_text(
                                errors="replace").splitlines()
                                if line.startswith("[ATAPI-SHARED] reads=")]
                            usb_baseline = produce_license_decision_usb_evidence(
                                boot_log, artifacts)
                            receipt = {
                                "verdict": "INCONCLUSIVE",
                                "scope": "installer-license-decision-frontier",
                                "guestRelease": "921",
                                "source": {"path": str(iso), "sha256": iso_after,
                                           "unchanged": True},
                                "preparedTarget": {"cloneBinding": prepared_clone,
                                                   "sourceLayout": prepared_layout,
                                                   "postIdentity": prepared_post,
                                                   "sourceUnchanged": True},
                                "targetClone": {"beforeIdentity": prepared_clone,
                                                "afterIdentity": clone_post,
                                                "semanticLayoutPreserved": True,
                                                "stoppedLayout": final_layout},
                                "installerNextState": next_state,
                                "priorAdmissions": {
                                    "noTargetControlReceipt": control_receipt_identity,
                                    "noTargetControlPng": control_png_identity,
                                    "afterSelectReceipt": after_select_receipt_identity,
                                    "afterSelectPng": after_select_png_identity,
                                },
                                "afterInfoAdmission": {
                                    "receiptIdentity": after_info_receipt_identity,
                                    "pngIdentity": after_info_png_identity,
                                    "cropHashes": after_info_admission_crops,
                                    "verdict": after_info_receipt["verdict"],
                                },
                                "licenseDecisionFrontier": frontier,
                                "shutdown": {"processStopped": proc.poll() is not None,
                                             "authenticPowerdown": False,
                                             "method": "scoped host cleanup; no modal action"},
                                "installerAtapi": {"bootLog": str(boot_log),
                                                   "summaries": summaries,
                                                   "opticalBootSelection": optical_boot,
                                                   "sysv": sysv},
                                "usbBaselineEvidence": usb_baseline,
                            }
                            receipt_path = artifacts / \
                                "inspect-installer-license-decision.json"
                            receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                            print(f"INCONCLUSIVE: retained license decision frontier; "
                                  f"evidence={receipt_path}")
                            return 4
            stop(proc, boot_log=boot_log)
            atapi = authenticate_stopped_shutdown(
                proc, boot_log, "9.2.1 installer inspection", iso_free=False)
            iso_after = sha256(iso)
            if no_target_control:
                if iso_after != iso_before:
                    raise JourneyError("source ISO changed during no-target control")
                assert next_state is not None
                next_items = next_state["items"]
                untitled = [item for item in next_items
                            if item["text"].strip().casefold() == "untitled"]
                selects = [item for item in next_items
                           if item["text"].strip().casefold() == "select"]
                final_log = boot_log.read_text(errors="replace")
                slave_markers = [line for line in final_log.splitlines()
                                 if line.startswith("[ATA] slave backend:")]
                if slave_markers:
                    raise JourneyError(
                        f"no-target control launched an ATA slave backend: {slave_markers}")
                control_verdict = ("PASS"
                                   if not any(item["actionable"] is True for item in selects)
                                   else "INCONCLUSIVE")
                receipt = {
                    "verdict": control_verdict,
                    "scope": "installer-destination-no-target-control",
                    "guestRelease": "921",
                    "source": {"path": str(iso), "sha256": iso_after,
                               "unchanged": True},
                    "bootSelection": optical_boot,
                    "secondaryAtaTarget": {
                        "attached": False, "created": False,
                        "childOverride": "NS_M18_ATA_SLAVE_IMAGE=<empty>",
                        "authoritativeBootLog": str(boot_log),
                        "slaveBackendMarkers": slave_markers,
                        "absenceVerdict": "PASS",
                    },
                    "installerNextState": next_state,
                    "destinationControl": {
                        "verdict": control_verdict,
                        "untitledCandidates": untitled,
                        "selectControls": selects,
                        "selectActionsPerformed": 0,
                        "untitledAbsenceIsPixelProof": False,
                    },
                    "shutdown": {"processStopped": proc.poll() is not None,
                                 "authenticPowerdown": True, "dumpDone": True},
                    "installerAtapi": atapi,
                }
                receipt_path = artifacts / "inspect-installer-destination-no-target.json"
                receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                print(f"{control_verdict}: retained no-target destination control; "
                      f"evidence={receipt_path}")
                return 0 if control_verdict == "PASS" else 4
            clone_post = immutable_file_identity(target)
            if iso_after != iso_before:
                raise JourneyError("source ISO changed during installer inspection")
            if (clone_post["dev"], clone_post["ino"]) != \
                    (prepared_clone["cloneDev"], prepared_clone["cloneIno"]):
                raise JourneyError("installer inspection replaced the disposable target clone")
            guest_changed = clone_post["sha256"] != prepared_clone["cloneSha256"]
            final_layout = inspect_target_layout(target, artifacts)
            if final_layout["apm"][1:] != prepared_layout["apm"][1:]:
                raise JourneyError(
                    "installer inspection changed the target's semantic APM/ATA/HFS layout")
            prepared_path = Path(prepared_clone["sourcePath"])
            prepared_post = immutable_file_identity(prepared_path)
            source_unchanged = (
                prepared_post["sha256"] == prepared_clone["sourceSha256"] and
                prepared_post["dev"] == prepared_clone["sourceDev"] and
                prepared_post["ino"] == prepared_clone["sourceIno"] and
                prepared_post["size"] == prepared_clone["sourceSize"] and
                prepared_post["mtimeNs"] == prepared_clone["sourceMtimeNs"])
            if not source_unchanged:
                raise JourneyError("prepared source identity changed during installer inspection")
            if select_sequence and immutable_file_identity(args.no_target_control_receipt) != \
                    control_receipt_identity:
                raise JourneyError("no-target control receipt changed during treatment")
            if select_sequence and immutable_file_identity(args.no_target_control_png) != \
                    control_png_identity:
                raise JourneyError("no-target control PNG changed during treatment")
            if after_info and (
                    immutable_file_identity(args.after_select_receipt) !=
                    after_select_receipt_identity or
                    immutable_file_identity(args.after_select_png) != after_select_png_identity):
                raise JourneyError("after-Select admission artifact changed during treatment")
            receipt = {
                "verdict": "PASS",
                "scope": ("installer-after-info-inspection" if after_info else
                          "installer-after-select-inspection" if after_select else
                          "installer-destination-frontier-inspection"
                          if args.inspect_installer_destination else
                          "installer-first-screen-inspection"),
                "guestRelease": "921",
                "source": {"path": str(iso), "sha256": iso_after, "unchanged": True},
                "preparedTarget": {"cloneBinding": prepared_clone,
                                   "sourceLayout": prepared_layout,
                                   "postIdentity": prepared_post,
                                   "sourceUnchanged": source_unchanged},
                "bootSelection": optical_boot,
                "noTargetControlAdmission": ({
                    "path": str(args.no_target_control_receipt.resolve()),
                    "receiptIdentity": control_receipt_identity,
                    "pngIdentity": control_png_identity,
                    "controlCropHashes": control_crop_hashes,
                    "treatmentCropHashes": next_state.get(
                        "preparedDestinationCalibration", {}).get("cropHashes"),
                    "sameGeometryDifferentPixels": (
                        control_crop_hashes != next_state.get(
                            "preparedDestinationCalibration", {}).get("cropHashes")),
                    "verdict": control_receipt["verdict"],
                } if select_sequence else None),
                "afterSelectAdmission": ({
                    "receiptIdentity": after_select_receipt_identity,
                    "pngIdentity": after_select_png_identity,
                    "verdict": after_select_receipt["verdict"],
                } if after_info else None),
                "targetClone": {"path": str(target),
                                "beforeIdentity": {
                                    "path": prepared_clone["clonePath"],
                                    "sha256": prepared_clone["cloneSha256"],
                                    "dev": prepared_clone["cloneDev"],
                                    "ino": prepared_clone["cloneIno"],
                                    "size": prepared_clone["cloneSize"],
                                    "mtimeNs": prepared_clone["cloneMtimeNs"],
                                },
                                "afterIdentity": clone_post,
                                "guestChanged": guest_changed,
                                "semanticLayoutPreserved": True,
                                "stoppedLayout": final_layout},
                "installerFirstState": {
                    "windowTitle": front.title, "buttons": buttons,
                    "ui": str(artifacts / "installer-first-ui.txt"),
                    "rawUidump": str(artifacts / "installer-first-ui.json"),
                    "png": str(artifacts / "installer-first.png"),
                    "destinationVerdict": "INCONCLUSIVE",
                    "reason": "first 9.2.1 destination/default state is retained for calibration",
                },
                "installerNextState": next_state,
                "shutdown": {"processStopped": proc.poll() is not None,
                             "authenticPowerdown": True, "dumpDone": True},
                "installerAtapi": atapi,
            }
            receipt_path = artifacts / ("inspect-installer-after-info.json" if after_info else
                                        "inspect-installer-after-select.json" if after_select else
                                        "inspect-installer-destination.json"
                                        if args.inspect_installer_destination else
                                        "inspect-installer.json")
            receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
            print(f"PASS: retained bounded 9.2.1 installer state; evidence={receipt_path}")
            return 0
        # #2640: SheepStation normally creates the system disk pre-formatted from the user's own
        # installer, so there is no Drive Setup step and Mac OS must NOT ask to initialise it.
        # Keyed on the Mac's recorded system_disk_format, never on what the screen shows, so a
        # regression that brings the prompt back FAILS here instead of being clicked through.
        # The blank fallback ("blank", or no record) keeps the original Drive Setup journey.
        preformatted = bool(profile) and profile.get("system_disk_format") == "preformatted"
        preformatted = preformatted or args.packaged_seed is not None
        if preformatted and (args.inspect_initial or args.initialize_only):
            raise JourneyError("Drive Setup inspection needs a blank target; create the Mac with "
                               "NS_PREFORMAT_SYSTEM_DISK=0 (#2640)")
        if preformatted:
            selection_evidence = {"verdict": "SKIPPED",
                                  "reason": "pre-formatted target (#2640); Drive Setup not opened"}
            preformatted_layout = subprocess.run(
                [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(target)],
                cwd=REPO, text=True, capture_output=True,
            ).stdout
            (artifacts / "preformatted-target-layout.txt").write_text(preformatted_layout)
            if "Apple_HFS" not in preformatted_layout or " vol='" not in preformatted_layout:
                raise JourneyError("pre-formatted target has no readable HFS volume before install")
            # Observe for a bounded window: the Finder raises its unreadable-disk alert while
            # mounting volumes, so one early snapshot could miss it.
            observed_until = time.monotonic() + 10.0
            volume = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
            # The Drive Setup path declares the guest screen size before its first click; this
            # path skips Drive Setup, so it must do the same. Without it every later click lands
            # at unscaled guest coordinates on an 800x600 product canvas (#2090) and the
            # installer's Welcome screen never advances (measured on #2640's first golden run).
            uidump.sync_guest_geometry(vnc, volume)
            while True:
                texts = volume.render()
                dialog = volume.front_dialog()
                if "Initialize" in texts or "unreadable" in texts:
                    (artifacts / "preformat-unexpected-prompt-ui.txt").write_text(texts + "\n")
                    vnc.capture(str(artifacts / "preformat-unexpected-prompt.png"))
                    raise JourneyError("pre-formatted target still produced an Initialize/"
                                       f"unreadable prompt:\n{texts}")
                if time.monotonic() >= observed_until and dialog is None:
                    break
                if time.monotonic() >= observed_until + 50.0:
                    raise JourneyError(f"an unexpected dialog stayed up:\n{texts}")
                time.sleep(1.0)
                volume = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
            (artifacts / "preformat-finder-ui.txt").write_text(volume.render() + "\n")
            vnc.capture(str(artifacts / "preformat-finder.png"))
            print("PREFORMAT-OBS: no Initialize/unreadable prompt; Drive Setup skipped", flush=True)
            deadline = time.monotonic() + 60.0
            while time.monotonic() < deadline:
                front = volume.front_window()
                if front is not None and front.title == guest.source_volume:
                    break
                installer_windows = volume.find(title=guest.source_volume, visible=True)
                if installer_windows:
                    vnc.click_when_converged(*installer_windows[0].content_bounds.center)
                time.sleep(1.0)
                volume = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
        else:
            utilities = installer.finder_open_and_wait(vnc, ui, proc, "Utilities")
            (artifacts / "utilities-ui.txt").write_text(utilities.render() + "\n")
            drive_setup = installer.finder_open_and_wait(
                vnc, ui, proc, "Drive Setup", window_title="Drive Setup",
            )
            (artifacts / "drive-setup-ui.txt").write_text(drive_setup.render() + "\n")
            vnc.capture(str(artifacts / "drive-setup.png"))
            setup_window = drive_setup.front_window()
            if setup_window is None or setup_window.title != "Drive Setup":
                raise JourneyError("Drive Setup did not own the front window")
            # Drive Setup's custom drive list is not a Control Manager control, so Backend A
            # cannot expose its rows. Anchor the second row to the semantically identified
            # window, then re-measure before any destructive action.
            vnc.key("down")
            time.sleep(0.3)
            vnc.key("down")
            time.sleep(1.0)
            selected = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
            (artifacts / "drive-setup-selected-ui.txt").write_text(selected.render() + "\n")
            vnc.capture(str(artifacts / "drive-setup-selected.png"))
            selection_evidence = ({
                "verdict": "INCONCLUSIVE",
                "reason": "no pixel calibration exists for this guest release",
            } if args.guest_release != "921" else authenticate_921_drive_selection(
                artifacts / "drive-setup.png", artifacts / "drive-setup-selected.png",
                drive_setup, selected))
            reversible_evidence = None
            if args.initialize_only:
                vnc.key("up")
                time.sleep(1.0)
                source_selected = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                (artifacts / "drive-setup-source-control-ui.txt").write_text(
                    source_selected.render() + "\n")
                vnc.capture(str(artifacts / "drive-setup-source-control.png"))
                source_control = authenticate_921_source_control(
                    artifacts / "drive-setup-source-control.png", source_selected)
                vnc.key("down")
                time.sleep(1.0)
                target_restored = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                (artifacts / "drive-setup-target-restored-ui.txt").write_text(
                    target_restored.render() + "\n")
                vnc.capture(str(artifacts / "drive-setup-target-restored.png"))
                restored = authenticate_921_drive_selection(
                    artifacts / "drive-setup.png",
                    artifacts / "drive-setup-target-restored.png",
                    drive_setup, target_restored)
                reversible_evidence = {"upToSource": source_control,
                                       "downToTarget": restored}
            if args.inspect_initial:
                if adapter is not None:
                    installer.stop_authentically(
                        vm_home, proc, boot_log=boot_log, owned_pid=installer_pid)
                else:
                    stop(proc, allow_verdict_failure=True, boot_log=boot_log)
                atapi = authenticate_stopped_shutdown(
                    proc, boot_log, "initial Drive Setup inspection", iso_free=False)
                if adapter is not None:
                    installer.retire_installer_exit_image(artifacts, boot_log)
                iso_after = sha256(iso)
                if iso_after != iso_before:
                    raise JourneyError("source ISO changed during initial Drive Setup inspection")
                receipt = {
                    "verdict": "PASS", "scope": "initial-drive-setup-inspection",
                    "guestRelease": args.guest_release,
                    # The requested arm, not proof of it: the admitted ROM is in boot.log.
                    "romRequested": "packaged-media-selection" if packaged else args.rom,
                    "source": {"path": str(iso), "sha256": iso_after, "unchanged": True},
                    "target": {
                        "path": str(target),
                        "separateTargetAttached": True,
                        "selectionInputs": ["Down", "Down"],
                        "selection": selection_evidence,
                        "snapshots": {
                            "driveSetup": str(artifacts / "drive-setup-ui.txt"),
                            "afterSelectionInputs": str(artifacts / "drive-setup-selected-ui.txt"),
                        },
                    },
                    "shutdown": {"processStopped": proc.poll() is not None,
                                 "authenticPowerdown": True, "dumpDone": True,
                                 "bootLog": str(boot_log)},
                    "installerAtapi": atapi,
                }
                receipt_path = artifacts / "initial-inspection.json"
                receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                print(f"PASS: initial Drive Setup inspection; evidence={receipt_path}")
                return 0

            # Until the separate native-pointer work lands, keep every synthetic absolute
            # motion step within the guest's measured +/-63 ADB report limit. A single jump
            # from the menu bar to this custom button drops its vertical component.
            initialize_x = setup_window.content_bounds.right - 63
            initialize_y = setup_window.content_bounds.bottom - 23
            waypoints = [(190, 50), (235, 90), (280, 130), (325, 170),
                         (370, 210), (413, 250), (413, 287)]
            cursor_x, cursor_y = waypoints[-1]
            while (cursor_x, cursor_y) != (initialize_x, initialize_y):
                delta_x = initialize_x - cursor_x
                delta_y = initialize_y - cursor_y
                cursor_x += max(-50, min(50, delta_x))
                cursor_y += max(-50, min(50, delta_y))
                waypoints.append((cursor_x, cursor_y))
            # Waypoints and the button target are guest coordinates from the UI dump; the
            # product window can scale a 640x480 guest into an 800x600 canvas (#2090).
            uidump.sync_guest_geometry(vnc, drive_setup)
            for x, y in waypoints:
                vnc.pointer_move(x, y)
                time.sleep(0.2)
            raw_press(vnc)

            # Waiting for the confirmation is a CONVERGENCE, not one sleep and one look. The old
            # code slept 2.0s, took a single snapshot, and failed the run outright -- and it failed
            # a run whose click had landed perfectly: the screenshot shows the Initialize dialog
            # plainly on screen with the cursor on the button, while that snapshot reported
            # modal=False and enumerated the FINDER's windows, having lost Drive Setup's entirely.
            # The dump goes intermittently blind while Drive Setup holds its modal, the same way
            # the Setup Assistant's modal starves it. So an absent dialog means "not yet", never
            # "the click failed", and the answer is to keep looking.
            deadline = time.monotonic() + 60.0
            init_prompt = None
            init_dialog = None
            drive_setup_front_since = None
            while time.monotonic() < deadline:
                try:
                    snap = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
                except TimeoutError:
                    time.sleep(0.5)
                    continue
                dialog = snap.front_dialog()
                if dialog is not None and dialog.title == "Initialize":
                    init_prompt, init_dialog = snap, dialog
                    break
                # Only re-press when Drive Setup's own window is genuinely front, which means no
                # modal is up and the click really was dropped. Require it to hold, so a transient
                # frame cannot drive a second press into a dialog the dump merely failed to see.
                front = snap.front_window()
                if front is not None and front.title == "Drive Setup" and not args.initialize_only:
                    now = time.monotonic()
                    if drive_setup_front_since is None:
                        drive_setup_front_since = now
                    elif now - drive_setup_front_since >= 5.0:
                        vnc.pointer_move(initialize_x, initialize_y)
                        time.sleep(0.2)
                        raw_press(vnc)
                        drive_setup_front_since = None
                else:
                    drive_setup_front_since = None
                time.sleep(1.0)
            if init_prompt is None:
                init_prompt = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
            (artifacts / "drive-setup-init-prompt-ui.txt").write_text(init_prompt.render() + "\n")
            vnc.capture(str(artifacts / "drive-setup-init-prompt.png"))
            if init_dialog is None:
                if args.initialize_only:
                    raise JourneyInconclusive(
                        "initialize-only click did not publish an authenticated confirmation")
                raise JourneyError(f"Drive Setup did not publish its confirmation:\n{init_prompt.render()}")
            uidump.click_item(vnc, init_prompt, init_dialog, text="Initialize", settle=3.0)

            # Returning to the Drive Setup window is not completion: it happens immediately while
            # the app still says "Writing the driver on the disk...". Require a stable partition map
            # plus readable HFS+ volume name/blessing from the target Drive Setup actually wrote.
            try:
                initialized_layout = wait_for_initialized_layout(target, proc)
            except JourneyError as exc:
                if args.initialize_only:
                    raise JourneyInconclusive(
                        "initialize-only confirmation produced no stable target layout") from exc
                raise
            (artifacts / "initialized-target-layout.txt").write_text(initialized_layout)
            if args.initialize_only:
                stop(proc, boot_log=boot_log)
                atapi = authenticate_stopped_shutdown(
                    proc, boot_log, "9.2.1 initialize-only", iso_free=False)
                installed = inspect_target_layout(target, artifacts)
                iso_after = sha256(iso)
                if iso_after != iso_before:
                    raise JourneyError("source ISO changed during initialize-only journey")
                receipt = {
                    "verdict": "PASS", "scope": "drive-setup-initialize-only",
                    "guestRelease": "921",
                    "source": {"path": str(iso), "sha256": iso_after, "unchanged": True},
                    "target": {"path": str(target), "sha256": sha256(target),
                               "installedLayout": installed},
                    "selection": selection_evidence,
                    "reversibleControl": reversible_evidence,
                    "shutdown": {"processStopped": proc.poll() is not None,
                                 "authenticPowerdown": True, "dumpDone": True},
                    "installerAtapi": atapi,
                }
                receipt_path = artifacts / "initialize-only.json"
                receipt_path.write_text(json.dumps(receipt, indent=2) + "\n")
                print(f"PASS: authenticated 9.2.1 target initialization; evidence={receipt_path}")
                return 0
            # Getting back to the installer CD is a CONVERGENCE, not a fixed three-step sequence.
            # A single window-list snapshot is a transient, and the old code treated one as proof:
            # seeing no Drive Setup window it concluded "Drive Setup closed itself", and when Drive
            # Setup put its window back up a second later the CD window was never reachable. That
            # failed a run whose disk had already been initialized perfectly (correct APM map,
            # blessed HFS+ volume) -- the expensive, authentic part of the journey thrown away by a
            # closeout race. The on-disk layout above is what proves initialization finished; from
            # here just drive the screen to the state we need, however many times it takes.
            deadline = time.monotonic() + 60.0
            captured_complete = False
            volume = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
            while time.monotonic() < deadline:
                front = volume.front_window()
                if front is not None and front.title == guest.source_volume:
                    break
                drive_windows = volume.find(title="Drive Setup", visible=True)
                if drive_windows:
                    if front is None or front.title != "Drive Setup":
                        vnc.click_when_converged(*drive_windows[0].content_bounds.center)
                    else:
                        if not captured_complete:
                            (artifacts / "drive-setup-complete-ui.txt").write_text(volume.render() + "\n")
                            vnc.capture(str(artifacts / "drive-setup-complete.png"))
                            captured_complete = True
                        vnc.key("super-q")
                        time.sleep(1.0)
                elif front is not None and front.title == "Utilities":
                    vnc.key("super-w")
                else:
                    installer_windows = volume.find(title=guest.source_volume, visible=True)
                    if installer_windows:
                        vnc.click_when_converged(*installer_windows[0].content_bounds.center)
                time.sleep(1.0)
                volume = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
        front = volume.front_window()
        if front is None or front.title != guest.source_volume:
            raise JourneyError(f"installer CD did not become frontmost:\n{volume.render()}")
        (artifacts / "installer-volume-ui.txt").write_text(volume.render() + "\n")
        launched = installer.finder_open_and_wait(
            vnc, ui, proc, "Mac OS Install", window_title=guest.installer_window,
        )
        (artifacts / "installer-ui.txt").write_text(launched.render() + "\n")
        vnc.capture(str(artifacts / "installer.png"))
        copy_timing = run_installer_copy_stage(
            vnc, ui, proc, artifacts,
            emulator_pid=(installer_pid() if installer_pid else
                          installer.managed_emulator_pid(vm_home) if vm_home else None),
            boot_log=boot_log, source_volume_title=guest.source_volume, vm_home=vm_home,
            lifecycle=lifecycle, boot_log_pin=boot_log_pin,
        )
        copy_log = stop_installer_after_copy(
            artifacts, boot_log, proc, vm_home=vm_home, packaged=adapter is not None,
            installer_pid=installer_pid, ata_access_ring_limit=ata_access_ring_limit,
            ata_ring_lease=ata_ring_lease, boot_log_pin=boot_log_pin)
    finally:
        vnc.close(shutdown_reactor=False)

    if owned is not None:
        owned.claim.verify(target)
    installed = inspect_target_layout(target, artifacts)
    installed["driveSetupSelection"] = selection_evidence
    if args.copy_phase_only:
        iso_after = sha256(iso)
        if iso_after != iso_before:
            raise JourneyError("source ISO changed during native install journey")
        result = {
            "verdict": "PASS",
            "scope": "installer-copy-phase",
            "timingClaim": False,
            "performanceClaim": False,
            "source": {"path": str(iso), "sha256": iso_after, "unchanged": True},
            "target": {"path": str(target), "installed": installed},
            "copyPhase": copy_timing,
            "packaged": packaged,
        }
        if os.environ.get("NS_E2E_INSTALL_INVALIDATION_SHADOW", "0") != "0":
            result["copyPhase"]["invalidationShadowAudit"] = {
                "summary": "PASS",
                "coverage": "legacy-expectation-vs-production-mode2-touches",
                "timingClaim": False,
                **parse_invalidation_shadow_summary(copy_log),
            }
        if os.environ.get("NS_E2E_INSTALL_MMIO_SITE_CENSUS", "0") != "0":
            result["copyPhase"]["mmioSiteCensus"] = parse_mmio_site_census(copy_log)
        if os.environ.get("NS_E2E_INSTALL_MMIO_SITE_DIRECT", "0") != "0":
            result["copyPhase"]["mmioSiteDirect"] = parse_mmio_site_direct(copy_log)
        if native_map_enabled:
            attribution = jit_native_map.write_attribution(
                artifacts / "installer-host-sample.txt",
                artifacts / "jit-native-map.tsv",
                artifacts / "jit-native-attribution.json",
            )
            full_cache_flushes = copy_log.read_text(errors="replace").count(
                "PPC-JIT-A64: block metadata pool full, flushing before compile"
            )
            if attribution["map_generation"] != full_cache_flushes:
                raise JourneyError(
                    "installer JIT native-map generation does not match sampled generation"
                )
            result["copyPhase"]["jitNativeAttribution"] = attribution
        result["installerPatchReceipt"] = LAST_PATCH_RECEIPT
        patch_failure = installer_patch_failure()
        if patch_failure is not None:
            result["verdict"] = "FAIL"
            result["failure"] = patch_failure
        result_path = artifacts / "copy-phase.json"
        result_path.write_text(json.dumps(result, indent=2) + "\n")
        if patch_failure is not None:
            print(f"FAIL: {patch_failure}; evidence={result_path}", file=sys.stderr)
            return 3
        print(f"PASS: native installer copy phase and target layout; evidence={result_path}")
        return 0
    lifecycle.observe("target-boot", "launch-requested")
    target_ui = work / "target-ui"
    product_target_boot = adapter is None and args.guest_release == "922"
    product_guard = None
    if adapter is not None:
        marked = adapter.mark_installed(vm_id)
        if marked["profile"].get("newworld_boot_role") != "target-pending":
            raise JourneyError("packaged native target was committed before its validation boot")
        target_proc, _target_reader = launch_packaged(installer.launch_overlays(
            target_ui, failure_evidence=artifacts,
            evidence_image=installer.target_exit_ram_image("post-restart-target")))
        target_log = packaged_log(target_proc, boot_log)
        if target_log is None:
            raise JourneyError("packaged native target did not publish an authoritative log")
    else:
        if product_target_boot:
            # #2642: the target boots through the product launcher (product VM policy), the
            # same path as `make e2e-installed-target`. The installer profile does not
            # apply that policy and left installed 9.2.2 disks in the failed-VM state.
            label = "e2e-native-atapi-target-boot"
            binary = Path(os.environ.get("NS_SLOT_BINARY") or session.EMULATOR).expanduser().resolve()
            start = int(time.time())
            target_proc, _target_reader, target_log = launch_product_target(target, label, target_ui)
            product_guard = bind_product_target(
                target_proc, target_log, invocation_start=start, expected_binary=binary, label=label)
        else:
            # The installed target boots on the installer's own machine recipe, with the ISO
            # detached (empty NS_M18_ATAPI_IMAGE) and the target as ATA master. The installer
            # profiles arm NS_M18_NK_WINDOW_SPLIT (#2090); this boot used to name the older
            # heavy-ata-aim-addbus recipe, which predates the split and never gained it. On an
            # installed 9.2.2 disk that recipe hangs before [SYSV] in a busy loop inside the NK
            # window (ppc=00f19df0), on v02.27 and v02.28 alike, while the same disk with the
            # split armed reaches Finder (#2642). Sharing the profile also keeps both boots on
            # one arm, as installer_launch_config already does for the ROM. This does not make
            # the target boot a product-launcher boot: `sheep boot --system` adds the ATI
            # stack, which this profile does not.
            target_proc, _target_reader, target_log = launch(
                profile=installer_profile, label="e2e-native-atapi-target-boot",
                env={
                    "NS_M18_ATAPI_IMAGE": "",
                    "NS_M18_ATA_IMAGE": str(target),
                    "NS_M18_NW_DISK_AUTOMOUNT": "1",
                    "NS_INPUT_LOCKOUT": "1",
                    "NS_UI_DUMP_DIR": str(target_ui),
                    "NS_UI_FOREGROUND_SNAPSHOT": "1",
                },
                expect=(f"[ATA] reads=;;[SYSV] osVersion=0x{guest.sysv};;"
                        "[READY] desktop settled"),
                timeout=300,
                prefs=launch_prefs,
            )
    target_text, ready = run_newworld.wait_for_text(
        target_log, "[READY] desktop settled", 180.0, target_proc,
    )
    if ready is None or f"[SYSV] osVersion=0x{guest.sysv}" not in target_text:
        raise JourneyError(f"installed separate target did not boot to {guest.name} Finder")
    lifecycle.observe("target-boot", "READY-observed", vm_home=vm_home, boot_log=target_log)
    if adapter is not None:
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            confirmed = adapter.profile(vm_id)["profile"]
            if confirmed.get("newworld_boot_role") == "installed":
                break
            time.sleep(0.2)
        else:
            raise JourneyError("packaged target reached Finder but installed role was not committed")
        assert_iso_free_atapi(target_text, "packaged target validation", require_summary=False)
    target_pid = owned_pid(target_proc, target_log)
    if packaged or session.resolve_console_transport() == "shm":
        # #29: the packaged target's SDL3 Console has no VNC listener; drive it over RPC/SHM.
        target_endpoint: int | Path = unique_rpc_socket(
            target_log.read_text(errors="replace"), "installed target")
    else:
        target_endpoint = vnc_port(target_log)
        if not run_newworld.wait_for_socket(target_endpoint, 20.0):
            raise JourneyError("installed target did not expose its VNC endpoint")
    if target_pid is not None:
        target_pid()
    target_vnc = open_guest_console(target_endpoint)
    try:
        if target_pid is not None:
            target_pid()
        # Only the 9.2.2 journey has measured and authenticated this delayed Startup
        # Item. 9.2.1 proceeds directly to the ordinary power lifecycle; any unknown
        # foreground owner remains a fail-closed shutdown result, not a guessed click.
        if guest.first_boot_assistant:
            installer.quit_first_boot_assistant(target_vnc, target_ui, target_proc, target_log)
    finally:
        target_vnc.close(shutdown_reactor=False)
    if product_target_boot:
        time.sleep(10.0)  # let a late alert draw before the single UIDUMP read
        assert_product_vm_policy(target_log.read_text(errors="replace"), target_ui)
    if adapter is not None:
        lifecycle.observe("restart-boot", "launch-requested")
        os.kill(target_pid() if target_pid else installer.managed_emulator_pid(vm_home),
                signal.SIGHUP)
        accepted_events = ("restarted", "vm-samepid-restarted")
        restarted_deadline = time.monotonic() + 120.0
        while time.monotonic() < restarted_deadline:
            events = installer.siliconsheep.parse_events(_target_reader.text())
            if any(event.get("event") in accepted_events for event in events):
                break
            if target_proc.poll() is not None:
                raise JourneyError("packaged supervisor exited during Restart")
            time.sleep(0.2)
        else:
            raise JourneyError("packaged supervisor did not report Restart")
        relaunched_log = packaged_log(target_proc, target_log, expected_generation=2)
        if relaunched_log is None:
            raise JourneyError("Restart did not publish a new authoritative boot log")
        relaunched_text, relaunched_ready = run_newworld.wait_for_text(
            relaunched_log, "[READY] desktop settled", 150.0, target_proc,
            expected_count=2,
        )
        if relaunched_ready is None or "[SYSV] osVersion=0x0922" not in installer.post_restart_slice(relaunched_text):
            raise JourneyError("post-Restart target did not reach 9.2.2 Finder/READY")
        lifecycle.observe("restart-boot", "READY-observed", vm_home=vm_home,
                          boot_log=relaunched_log)
        assert_iso_free_atapi(relaunched_text, "post-Restart target", require_summary=False)
        stop_packaged_boundary(vm_home, target_proc, relaunched_log, artifacts,
                               "post-restart-target", owned_pid=owned_pid(target_proc, relaunched_log))
        # #3013: the first stop of the installed Mac is where the app turns the schedule off.
        # The reader thread may lag the supervisor's exit by a moment; wait briefly for it.
        events_deadline = time.monotonic() + 10.0
        while True:
            events = installer.siliconsheep.parse_events(_target_reader.text())
            if any(e.get("event") == "stopped" for e in events) or time.monotonic() > events_deadline:
                break
            time.sleep(0.2)
        installed["softwareUpdateSchedule"] = journey_schedule_off_witness(events, target)
        lifecycle.observe("post-restart-target", "software-update-schedule-off")
        first_target_final = target_log.read_text(errors="replace")
        restart_final = relaunched_log.read_text(errors="replace")
        if reset_ack_count(first_target_final) < 1:
            raise JourneyError("target boot lacks authentic RESET acknowledgement")
        if powerdown_ack_count(restart_final) < 1:
            raise JourneyError("post-Restart target lacks authentic POWERDOWN acknowledgement")
        for label, final_text in (("target", first_target_final), ("restart", restart_final)):
            assert_iso_free_atapi(final_text, f"{label} target", require_summary=True)

        backup_event = adapter.backup(vm_id)
        backup = backup_event["backup"]
        if backup.get("reason") != "manual" or backup.get("newworldBootRole") != "installed":
            raise JourneyError("managed backup did not bind the installed disk to its startup role")
        if owned is not None:
            owned.claim.verify(target)
        if not recovery_sentinel(target, add=True):
            raise JourneyError("durable state-B disk sentinel was not visible before restore")

        lifecycle.observe("mutated-boot", "launch-requested")
        mutated_proc, _mutated_reader = launch_packaged(installer.launch_overlays(
            target_ui, failure_evidence=artifacts,
            evidence_image=installer.target_exit_ram_image("mutated-target")))
        mutated_log = packaged_log(mutated_proc, relaunched_log)
        if mutated_log is None:
            raise JourneyError("mutated target did not publish an authoritative boot log")
        mutated_text, mutated_ready = run_newworld.wait_for_text(
            mutated_log, "[READY] desktop settled", 150.0, mutated_proc,
        )
        if mutated_ready is None or "[SYSV] osVersion=0x0922" not in mutated_text:
            raise JourneyError("mutated durable disk state did not boot to Finder")
        lifecycle.observe("mutated-boot", "READY-observed", vm_home=vm_home,
                          boot_log=mutated_log)
        stop_packaged_boundary(vm_home, mutated_proc, mutated_log, artifacts, "mutated-target",
                               owned_pid=owned_pid(mutated_proc, mutated_log))
        mutated_final = mutated_log.read_text(errors="replace")
        if powerdown_ack_count(mutated_final) < 1:
            raise JourneyError("mutated state B boot lacks authentic POWERDOWN acknowledgement")
        assert_iso_free_atapi(mutated_final, "mutated state B boot", require_summary=True)

        restored_event = adapter.restore(vm_id, str(backup["id"]))
        restored_target = Path(restored_event["profile"]["system_disk"])
        backup_list = adapter.backups(vm_id).get("backups", [])
        if not any(item.get("reason") == "pre-restore" for item in backup_list):
            raise JourneyError("restore did not preserve state B as a pre-restore rollback backup")
        if owned is not None:
            owned.claim.verify(restored_target)
        if recovery_sentinel(restored_target, add=False):
            raise JourneyError("managed restore retained state B instead of returning state A")
        lifecycle.observe("restored-boot", "launch-requested")
        restored_proc, _restored_reader = launch_packaged(installer.launch_overlays(
            target_ui, failure_evidence=artifacts,
            evidence_image=installer.target_exit_ram_image("restored-target")))
        restored_log = packaged_log(restored_proc, mutated_log)
        if restored_log is None:
            raise JourneyError("restored target did not publish an authoritative boot log")
        restored_text, restored_ready = run_newworld.wait_for_text(
            restored_log, "[READY] desktop settled", 150.0, restored_proc,
        )
        if restored_ready is None or "[SYSV] osVersion=0x0922" not in restored_text:
            raise JourneyError("restored state A did not boot to 9.2.2 Finder")
        lifecycle.observe("restored-boot", "READY-observed", vm_home=vm_home,
                          boot_log=restored_log)
        stop_packaged_boundary(vm_home, restored_proc, restored_log, artifacts,
                               "restored-target",
                               owned_pid=owned_pid(restored_proc, restored_log))
        restored_final = restored_log.read_text(errors="replace")
        if powerdown_ack_count(restored_final) < 1:
            raise JourneyError("restored state A boot lacks authentic POWERDOWN acknowledgement")
        assert_iso_free_atapi(restored_final, "restored state A boot", require_summary=True)
        stopped_proc, stopped_log = restored_proc, restored_log
    else:
        relaunched_log = None
        mutated_log = None
        restored_log = None
        stop(target_proc, boot_log=target_log, product_guard=product_guard)
        stopped_proc, stopped_log = target_proc, target_log
    # The product boot does not arm NS_TERM_DUMP, so it prints no [DUMP-DONE]; its POWERDOWN
    # receipt is the shutdown evidence, as for a packaged stop.
    require_dump = (not product_target_boot and (adapter is None or
                    installer.launch_overlays(target_ui).get("NS_TERM_DUMP") == "1"))
    authenticate_stopped_shutdown(stopped_proc, stopped_log, "final native target boot",
                                  require_dump=require_dump,
                                  product_boot=product_target_boot)
    installed["isoFreeBoot"] = {
        "systemVersion": f"0x{guest.sysv}", "ready": True, "bootLog": str(target_log),
        "restartBootLog": str(relaunched_log) if relaunched_log else None,
        "mutatedBootLog": str(mutated_log) if mutated_log else None,
        "restoredBootLog": str(restored_log) if restored_log else None,
    }

    iso_after = sha256(iso)
    if iso_after != iso_before:
        raise JourneyError("source ISO changed during native install journey")
    receipt_target = restored_target if adapter is not None else target
    if owned is not None:
        owned.claim.verify(receipt_target)
    raw_target, file_mapping_prerequisite = stopped_target_evidence(receipt_target)
    clean_unmounted = raw_target["cleanUnmounted"] is True
    final_verdict = stopped_lifecycle_verdict(
        args.guest_release, file_mapping_prerequisite["status"], clean_unmounted)
    native_record = native_install_witness(NATIVE, boot_log, target_log)
    if native_record.get("unproven") and final_verdict == "PASS":
        final_verdict = "INCONCLUSIVE"  # the arm is part of the claim
    # #3245 review: a passing lifecycle whose installer boot did not apply the patch FAILs
    # (exit 3). Returned, not raised: raising here would let run_and_cleanup overwrite the
    # finished lifecycle.json with a partial record.
    patch_failure = installer_patch_failure() if final_verdict == "PASS" else None
    if patch_failure is not None:
        final_verdict = "FAIL"
    result = {
        "verdict": final_verdict,
        "guestRelease": args.guest_release,
        "romRequested": "packaged-media-selection" if packaged else args.rom,
        "systemVersion": f"0x{guest.sysv}",
        "source": {"path": str(iso), "sha256": iso_after, "unchanged": True},
        "target": {"path": str(receipt_target), "installed": installed,
                   "stoppedRaw": raw_target},
        "shutdown": {
            "status": "PASS" if clean_unmounted else "INCONCLUSIVE",
            "processStopped": stopped_proc.poll() is not None,
            "authenticPowerdown": True,
            "dumpDone": "[DUMP-DONE] atexit dumps complete" in
                        stopped_log.read_text(errors="replace"),
            "diskCleanUnmounted": clean_unmounted,
            "bootLog": str(stopped_log),
        },
        "isoFreeFinder": {"ready": True, "systemVersion": f"0x{guest.sysv}",
                          "atapiSummaryAuthenticated": True},
        "fileMappingPrerequisite": file_mapping_prerequisite,
        "recovery": {
            "backup": backup if adapter is not None else None,
            "restoredPath": str(restored_target) if adapter is not None else None,
            "stateBRemoved": True if adapter is not None else None,
        },
        "runs": {
            "installer": str(boot_log), "target": str(target_log),
            "restart": str(relaunched_log) if relaunched_log else None,
            "mutated": str(mutated_log) if mutated_log else None,
            "restored": str(restored_log) if restored_log else None,
        },
        "packaged": packaged,
        "webviewCreated": args.existing_vm_id is not None,
        "nativeNvram": native_record,
        "installerPatchReceipt": LAST_PATCH_RECEIPT,
        "targetFastPath": fast_path.receipts(stopped_log.read_text(errors="replace"), runner="native-atapi-target"),
    }
    if patch_failure is not None:
        result["failure"] = patch_failure
    lifecycle.finish(result, required=True)
    if patch_failure is not None:
        print(f"FAIL: {patch_failure}; evidence={artifacts / 'lifecycle.json'}", file=sys.stderr)
        return 3
    print(f"{final_verdict}: native install lifecycle; evidence={artifacts / 'lifecycle.json'}")
    return 0 if final_verdict == "PASS" else 4


def install_admission_mode(args: argparse.Namespace) -> str:
    # Copy-only is the established A/B campaign entry point. Keep its census,
    # as well as the isolated live inspection runs whose calibration binds the
    # census receipt, and explicit host sampling. Ordinary completion uses
    # private media and slot-owned endpoints, so it can hold one shared token.
    inspection = args.initialize_only or args.inspect_initial or any(
        value for name, value in vars(args).items() if name.startswith("inspect_installer"))
    if args.copy_phase_only or inspection or os.environ.get(
            "NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", "0") != "0":
        return "exclusive"
    return "shared"


def require_install_admission(*, mode: str = "shared", cli: bool = False) -> None:
    """Reuse a sufficient boot-pool admission or acquire it before the journey."""
    admitted = os.environ.get("NS_BOOT_ADMITTED")
    if admitted == "exclusive":
        return
    if admitted in {"shared", "1"}:
        if mode == "shared":
            return
        raise JourneyError("native install mode requires exclusive boot admission; "
                           "run the outer command under 'ns-host-lease exclusive'")
    if os.environ.get("NS_HOST_EXCLUSIVE_TOKEN"):
        raise JourneyError("native install got a machine-wide lease without boot-pool "
                           "admission; enter the boot pool before taking that lease")
    if not cli:
        raise JourneyError(f"native install requires {mode} boot admission; "
                           f"run the outer command under 'ns-host-lease {mode}'")

    # The target lookup and launch both enter via sheep's shared admission.
    # Hold the journey's admission before either phase and before any separate
    # census lease. The wrapper runs the payload only after admitting it and
    # can also recognise a live exclusive ancestor with a stripped marker.
    os.execv(HOST_LEASE, [
        str(HOST_LEASE), mode, "--purpose", "native install journey", "--",
        "env", f"NS_BOOT_ADMITTED={mode}", sys.executable, *sys.orig_argv[1:],
    ])


def main(argv: list[str] | None = None, *, cli: bool = False) -> int:
    global LAST_ARTIFACTS, PENDING_LIFECYCLE, LAST_COPY_VERDICT
    global INSTALLER_PATCH_CONTEXT, LAST_PATCH_RECEIPT
    LAST_ARTIFACTS = None
    PENDING_LIFECYCLE = None
    LAST_COPY_VERDICT = None
    INSTALLER_PATCH_CONTEXT = None
    LAST_PATCH_RECEIPT = None
    argv = list(sys.argv[1:] if argv is None else argv)
    # Calibration is deliberately offline: it must neither wait for the host
    # emulator lease nor make any guest input merely to own already-stopped evidence.
    if ("--calibrate-prestart-receipt" in argv or
            "--recheck-prestart-calibration" in argv or
            "--calibrate-copy-sheet-receipt" in argv or
            "--recheck-copy-sheet-calibration" in argv or
            "--calibrate-one-start-receipt" in argv or
            "--recheck-one-start-control" in argv or
            "--calibrate-stage-transition-receipt" in argv or
            "--recheck-stage-transition-calibration" in argv):
        parser = argparse.ArgumentParser(description="offline pre-Start evidence calibration")
        mode = parser.add_mutually_exclusive_group(required=True)
        mode.add_argument("--calibrate-prestart-receipt", type=Path)
        mode.add_argument("--recheck-prestart-calibration", type=Path)
        mode.add_argument("--calibrate-copy-sheet-receipt", type=Path)
        mode.add_argument("--recheck-copy-sheet-calibration", type=Path)
        mode.add_argument("--calibrate-one-start-receipt", type=Path)
        mode.add_argument("--recheck-one-start-control", type=Path)
        mode.add_argument("--calibrate-stage-transition-receipt", type=Path)
        mode.add_argument("--recheck-stage-transition-calibration", type=Path)
        parser.add_argument("--receipt-sha256", required=True)
        parser.add_argument("--output", type=Path)
        offline = parser.parse_args(argv)
        if not re.fullmatch(r"[0-9a-f]{64}", offline.receipt_sha256):
            parser.error("--receipt-sha256 must be 64 lowercase hex digits")
        if offline.calibrate_prestart_receipt:
            if offline.output is None:
                parser.error("--calibrate-prestart-receipt requires --output")
            result = produce_prestart_calibration(
                offline.calibrate_prestart_receipt, offline.receipt_sha256, offline.output)
            print("INCONCLUSIVE: owned VERIFIED_PRESTART_CALIBRATION; "
                  f"evidence={result['receiptPath']} sha256={result['receiptSha256']}")
            return 4
        if offline.calibrate_copy_sheet_receipt:
            if offline.output is None:
                parser.error("--calibrate-copy-sheet-receipt requires --output")
            result = produce_copy_sheet_calibration(
                offline.calibrate_copy_sheet_receipt, offline.receipt_sha256, offline.output)
            print("INCONCLUSIVE: owned VERIFIED_COPY_SHEET_CALIBRATION; "
                  f"evidence={result['receiptPath']} sha256={result['receiptSha256']}")
            return 4
        if offline.calibrate_one_start_receipt:
            if offline.output is None:
                parser.error("--calibrate-one-start-receipt requires --output")
            result = produce_one_start_control_bundle(
                offline.calibrate_one_start_receipt, offline.receipt_sha256, offline.output)
            print("INCONCLUSIVE: owned VERIFIED one-Start control; "
                  f"evidence={result['receiptPath']} sha256={result['receiptSha256']}")
            return 4
        if offline.calibrate_stage_transition_receipt:
            if offline.output is None:
                parser.error("--calibrate-stage-transition-receipt requires --output")
            result = produce_stage_transition_calibration(
                offline.calibrate_stage_transition_receipt,
                offline.receipt_sha256, offline.output)
            print("INCONCLUSIVE: owned VERIFIED_STAGE_TRANSITION_CALIBRATION; "
                  f"evidence={result['receiptPath']} sha256={result['receiptSha256']}")
            return 4
        if offline.output is not None:
            parser.error("--recheck-prestart-calibration does not accept --output")
        valid = (recheck_copy_sheet_calibration(
            offline.recheck_copy_sheet_calibration, offline.receipt_sha256)
            if offline.recheck_copy_sheet_calibration else
            recheck_one_start_control_bundle(
                offline.recheck_one_start_control, offline.receipt_sha256)
            if offline.recheck_one_start_control else recheck_prestart_calibration(
                offline.recheck_prestart_calibration, offline.receipt_sha256)
            if offline.recheck_prestart_calibration else
            recheck_stage_transition_calibration(
                offline.recheck_stage_transition_calibration, offline.receipt_sha256))
        print("VALID" if valid else "INVALID")
        return 0 if valid else 3
    parser = live_parser()
    args = parser.parse_args(argv)
    mode = install_admission_mode(args)
    require_install_admission(mode=mode, cli=cli)

    def run_and_cleanup(custody: ExitStack) -> int:
        if bool(args.existing_library) != bool(args.existing_vm_id):
            parser.error("--existing-library and --existing-vm-id must be supplied together")
        args.claimed_adapter = None
        if args.existing_library is not None:
            try:
                claim = install_ownership.ExistingInstall(
                    args.existing_library, args.existing_vm_id, custody)
            except OSError as exc:
                raise JourneyError(f"cannot claim existing installer VM: {exc}") from exc
            args.claimed_adapter = install_ownership.ClaimedAcceptance(
                args.package_binary, claim, emulator=args.emulator)
            custody.callback(args.claimed_adapter.cleanup)
        try:
            try:
                code = _main(argv, parser, args)
            except BaseException as exc:
                # #2524: copy the installer rundir (after its exit drain) before cleanup's
                # Power key and SIGTERM. Never alters `exc` or the exit code.
                if PENDING_LIFECYCLE is not None:
                    PENDING_LIFECYCLE.finish({"observationStatus": "partial", "terminalError": {
                        "type": type(exc).__name__, "message": str(exc)}})
                retain_pending_installer_evidence(error=exc)
                if isinstance(exc, InstallerLeaseRefusal):
                    if exc.record["verdict"] == "FAIL":
                        print(f"FAIL: {exc}", file=sys.stderr)
                        return 1
                    print(f"INCONCLUSIVE: {exc}", file=sys.stderr)
                    return 4
                raise
            retain_pending_installer_evidence(returned=code)
            return code
        finally:
            cleanup()
            installer.cleanup_active_launches()
            installer.vnc_driver.shutdown()

    def run_with_custody() -> int:
        with ExitStack() as custody:
            if cli and args.existing_library is not None:
                def terminate(signum, _frame):
                    raise SystemExit(128 + signum)

                previous = signal.signal(signal.SIGTERM, terminate)
                custody.callback(signal.signal, signal.SIGTERM, previous)
            return run_and_cleanup(custody)

    def publish_host_receipt(name: str, evidence: dict[str, object], code: int | None) -> int | None:
        if LAST_ARTIFACTS is None:
            return code
        try:
            run_newworld.write_json_artifact(LAST_ARTIFACTS / name, evidence)
        except OSError as exc:
            print(f"installer host-exclusive evidence unavailable: {exc}", file=sys.stderr)
            if code == 0:
                print("INCONCLUSIVE: installer host-exclusive evidence could not be published",
                      file=sys.stderr)
                return 4
        return code

    inherited_token = os.environ.get("NS_HOST_EXCLUSIVE_TOKEN")
    if inherited_token:
        code = None
        try:
            code = run_with_custody()
        finally:
            code = publish_host_receipt("host-exclusive-parent.json", {
                "ownership": "inherited",
                "token": inherited_token,
                "liveEvidencePath": os.environ.get("NS_HOST_EXCLUSIVE_EVIDENCE"),
                "finalReleaseObserved": False,
            }, code)
        assert code is not None
        return code
    if mode == "shared":
        return run_with_custody()

    # Explicit isolated diagnostics keep their whole-journey census receipt.
    lease = run_newworld.HostExclusiveLease(
        # Functional serialization needs an atomic coordinator and a foreign-
        # emulator census, not a quiet-host performance window. A zero-duration
        # admission records unrelated CPU without imposing a ceiling, while
        # `_wait_for_idle` still refuses any foreign emulator in that sample.
        # This functional path does not establish quiet-host timing acceptance.
        idle_seconds=0.0, max_other_cpu=100.0, wait_seconds=1800.0,
        record_load_only=True)
    code = None
    try:
        with lease:
            code = run_with_custody()
    finally:
        # __exit__ has added release/thermal facts. Keep them outside the lock directory.
        if LAST_ARTIFACTS is not None:
            code = publish_host_receipt("host-exclusive.json", lease.evidence, code)
    assert code is not None
    return code


def cli_main(argv: list[str] | None = None) -> int:
    try:
        code = main(argv, cli=True)
    except JourneyInconclusive as exc:
        print(f"INCONCLUSIVE: {exc}", file=os.sys.stderr)
        code = 4
    except JourneyUnmeasured as exc:
        print(f"UNMEASURED: {exc}", file=os.sys.stderr)
        try:
            write_unmeasured_refusal(str(exc))
        except OSError as write_error:
            print(f"installer refusal receipt unavailable: {write_error}", file=os.sys.stderr)
        code = UNMEASURED_EXIT
    except (JourneyError, installer.siliconsheep.AcceptanceError,
            run_newworld.HostExclusiveError, subprocess.CalledProcessError,
            TimeoutError) as exc:
        # The #3245 copy verdict is appended after the unchanged message; rc stays 3.
        print(f"FAIL: {exc}{install_stall.fail_suffix(LAST_COPY_VERDICT)}", file=os.sys.stderr)
        code = 3
    finally:
        cleanup()
        installer.cleanup_active_launches()
        installer.vnc_driver.shutdown()
    return code


if __name__ == "__main__":
    raise SystemExit(cli_main())
