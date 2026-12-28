#!/usr/bin/env python3
"""Private Photoshop 7.0.1 first-launch correctness workload for NewWorld 9.2.2."""

from __future__ import annotations

from contextlib import ExitStack
import argparse
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import shlex
import stat
import sys
import tempfile
import time
from typing import Any
import uuid

from PIL import Image, ImageChops, ImageStat

from generate_photoshop_filter_fixture import generate as generate_filter_fixture
from generate_photoshop_filter_fixture import fixture_path, guest_walk
from sse2e import (
    drive,
    expected_failure,
    fast_path,
    file_dialog,
    finder as finder_mod,
    guards,
    jit_native_map,
    menus,
    native_nvram,
    observe,
    ocr,
    phase_profile,
    scenario,
    session,
    uidump,
    vm_policy,
    waits,
    work_count,
)
from sse2e.driver import UiDriver
from sse2e.journey import (
    Workload,
    capture_state as _capture_state,
    host_contention_snapshot as _host_contention_snapshot,
    start_profile as _start_profile,
    validate_provenance as _validate_provenance,
)
from sse2e.process_census import Census, CensusUnmeasured, QuitWitness
from sse2e.session import (
    BootAdmissionError,
    LeaseBoundClient,
    LifecycleLeaseError,
    REQUIRE_HEARTBEAT_QUIET_ENV,
    SlotRunner,
    UNSET_TREATMENT_VALUE,
    _ancestor_pids,
    _shared_boot_admission,
    file_sha256,
    treatment_from_environment,
    wait_for_port,
)
from sse2e.vnc import Vnc
from sse2e.photoshop_evidence import (
    FilterEvidenceUnmeasured,
    QuitCompletionUnmeasured,
    ReadinessUnmeasured,
    FILTER_CANVAS_BOX,
    FILTER_CANVAS_MAX_QUADRANT_WHITE,
    FILTER_CANVAS_POLL_INTERVAL_S,
    FILTER_CANVAS_SETTLE_TIMEOUT_S,
    _artifact_dir,
    _artifact_path,
    _canvas_quadrant_white_fractions,
    _capture_settled_filter_canvas,
    _clone_disk,
    _coherent_native_check,
    _decoded_tiff_rgb,
    _defer_private_filter_evidence,
    _expected_failure_banner,
    _expected_failure_outcome,
    _filter_canvas_is_painted,
    _filter_profile_requested,
    _native_unmeasured,
    _parse_unsharp_settings,
    _private_filter_pixel_evidence,
    _qualify_vm,
    _record_failure_log,
    _record_pass,
    _record_witness_provenance,
    _verify_private_tiff_rgb,
    _witness_overlays,
    _write_result,
    _write_unsharp_sampling_evidence,
    _s,
    register_smoke_owner,
    unsharp_settings,
)
from sse2e.photoshop_finder import (
    _FinderInputRefused,
    _FinderOpenEvidence,
    _actionable_finder_window,
    _app_suffix,
    _coherent_vmon_dserr_check,
    _dispatch_finder_input,
    _finder_front_is,
    _finder_input,
    _finder_opened,
    _finder_reply_advanced,
    _make_driver,
    _non_modal_guard_pipeline,
    _open_app_from_finder,
    _open_finder_path,
    _open_private_unix,
    _post_ready_dserr,
    _settle_qualified_finder_desktop,
    _verify_coherent_vmon_log,
    _vmon_disk_label_selected,
    _vmon_file_open_enabled,
    _vmon_finder_front,
    _vmon_indexing_progress,
    _vmon_open_boot_volume,
    _vmon_restoration_seen,
    _vmon_wait_actionable_desktop,
    _wait_for_finder_front,
)
from sse2e.photoshop_workload import (
    _PrivateFilterObservations,
    _bind_private_tiff_launch,
    _collect_process_census,
    _configure_unsharp_settings,
    _discard_private_filter_document,
    _dismiss_default_color_dialog,
    _exercise_document,
    _observe_private_filter_baseline,
    _observe_vmon_app_phase,
    _observe_vmon_quit,
    _prepare_private_tiff_root,
    _private_discard_button,
    _private_discard_gesture,
    _private_filter_modal,
    _private_fixture_windows,
    _private_save_question_filename,
    _private_tiff_engine_args,
    _private_tiff_walk,
    _private_window_bounds_valid,
    _process_census_safety,
    _quit_photoshop,
    _relaunch_to_first_ui,
    _retain_private_prompt_refusal,
    _seal_private_tiff,
    _wait_private_filter_complete,
    _wait_private_photoshop_window,
    _wait_vmon_first_modal,
    _witness_private_tiff_document,
    _witness_private_tiff_unix,
)

register_smoke_owner(sys.modules[__name__])



HERE = Path(__file__).resolve().parent
DEFAULT_DISK = Path("/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk")
LEGACY_DIRTY_DISK = Path(
    "/Users/Shared/macemu/photoshop701-installed-treatment-crash-20260730.dsk")
PROFILE = "newworld-e2e-v0228"
# #2851 New Classic census: NS_E2E_CENSUS_PROFILE swaps the product profile for an
# explicitly named profile (e.g. newclassic-*) so the same runner can score New Classic. Unset (the
# default, and every product/gate run) leaves PROFILE byte-identical. It does NOT make the
# runner's product-only witnesses ([VM-STATE] policy, GMAC, cutover) apply to newclassic;
# a failure on those is a contract mismatch, not a guest result.
PROFILE = os.environ.get("NS_E2E_CENSUS_PROFILE") or PROFILE
FILTER_BRIDGE_CENSUS_ENV = "NS_E2E_PHOTOSHOP_FILTER_BRIDGE_CENSUS"
BRIDGE_COUNTS_ENV = "NS_WP3_BRIDGE_COUNTS"

VMON_PROFILE = "heavy-finder-v0227-vmon"
VMON_SLOT_TIMEOUT = 3600
VMON_FINDER_TIMEOUT = 1800.0
VMON_FINDER_UIDUMP_TIMEOUT = 360.0
VMON_FINDER_OPEN_TIMEOUT = 60.0
VMON_LAUNCH_EVIDENCE_INTERVAL = 30.0
VMON_LAUNCH_EVIDENCE_LIMIT = 64
VMON_QUIT_OBSERVATION_TIMEOUT = 120.0
VMON_PROCESS_SAFETY_TIMEOUT = 240.0
VMON_PROCESS_PRE_QUIT_TIMEOUT = 240.0
VMON_PROCESS_POST_QUIT_TIMEOUT = 600.0
# This pinned Photoshop 9.2.2 medium places its boot volume label here on the
# 640x480 desktop. W13's full-frame OCR missed all six drawn labels; the same
# six frames' enlarged label crops read `untitled`, while READY and +200 blank
# controls did not. This crop says nothing about another medium or resolution.
VMON_DISK_LABEL_CROP = (566, 60, 625, 77)
PHOTOSHOP_DIALOG_CLEAR_TIMEOUT = 60.0
VMON_EXTRA_ENV = {
    "NS_M18_EDP_REDIRECT": "1",
    "NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR": "1",
    "NS_JIT_ARENA_POSTPUBLISH": "1",
    # UI-AUTH arms independently since #2249. The selector census inserts a
    # JIT chain break at FE06, which would perturb this lifecycle arm.
    "NS_IDLE_STAT": "1",
    "NS_SHEEPSSL": "0",
}

# #2871 Phase C prep: opt-in v02.28 Coherent Memory VM-on Photoshop lane.
# Strictly default-OFF; preserves legacy v02.27 Routed (NS_E2E_PHOTOSHOP_VMON=1)
# and v02.28 VM-off (NS_E2E_PHOTOSHOP_VMON=0) arms byte-for-byte. Passing
# NS_M18_COHERENT_VM_ON=1 works both before and after Phase B default-ON, and
# omitting NS_WP3 exercises automatic WP3-K Stage 6 arming in main_unix.cpp.
COHERENT_VMON_PROFILE = "newworld-native-product-v0228"
COHERENT_VMON_SLOT_TIMEOUT = 600
COHERENT_VMON_FINDER_TIMEOUT = 240.0
COHERENT_VMON_EXTRA_ENV: dict[str, str] = {
    "NS_M18_GUEST_VM_OFF": "0",
    "NS_UI_AUTH": "1",
    "NS_IDLE_STAT": "1",
    "NS_UI_FOREGROUND_SNAPSHOT": "1",
    "NS_SHEEPSSL": "0",
}
# #3422 A: the Coherent VM-on arm stands in for a SheepStation 9.2.2 Mac with VM on, which
# has native NVRAM by default (#2759), so --coherent-vmon boots with a fresh private device
# (sse2e.native_nvram) unless --native-nvram off. The legacy v02.27 Routed arm
# (NS_E2E_PHOTOSHOP_VMON=1) and the VM-off arms never take it: v02.27 cannot carry the device
# and the VM-off arms are timing/regression baselines whose launch must not change.
NATIVE_BUNDLE_DIR = "native-nvram"


WITNESS_ENV = "NS_E2E_WITNESS_ENVS"
# These are diagnostic outputs used by #2341's lifecycle arms, not profile,
# media, clock, routing or treatment controls. Keep the set finite: admitting a
# name proves only explicit forwarding, never that its observer ran in-guest.
WITNESS_NAMES = frozenset({
    "NS_M18_NK_WINDOW_GUARD", "NS_EXIT_RAMDUMP", "NS_M18_2337_SHUTDOWN_HISTORY",
})
MAX_WITNESSES = 3


PHOTOSHOP = Workload(
    name="photoshop701-smoke",
    folders=("untitled", "Applications (Mac OS 9)", "Adobe Photoshop 7"),
    app="Adobe Photoshop 7.0",
    app_signal="Adobe Photoshop 7.0",
    activity=((15.0, "noop"),),
)
# Neutral default under /Users/Shared, overridable with NS_E2E_PHOTOSHOP_FIXTURE (#2527); the
# guest's Open-dialog walk and the window title below are derived from this one path.
FILTER_FIXTURE_HOST = fixture_path()
UNSHARP_SETTINGS = unsharp_settings(os.environ.get("NS_E2E_PHOTOSHOP_UNSHARP"))
# Frames sampled per attempt with no intervening input, and the delay before
# each one.
#
# A FIXED spacing is the trap here. The classic caret runs on a CaretTime
# cadence -- 8 ticks by default, so a ~0.267 s period -- and each sample also
# costs a roughly constant capture + OCR. A constant sleep therefore makes the
# whole sampler periodic, and it can beat against the caret and revisit nearly
# the same phase every time. Measured on run newworld-photoshop701-20260804-001447:
# six consecutive samples at a fixed 0.30 s all read the field blank even though
# the retained pixels show the caret moving between them, and the unobstructed
# frame only arrived on the eleventh sample.
#
# So vary the delay instead. These values are deliberately irregular and share
# no common factor with the caret period, which keeps the sampler from locking
# to any single phase no matter how long capture and OCR take.
UNSHARP_SAMPLE_DELAYS = (0.05, 0.17, 0.09, 0.23, 0.13, 0.07, 0.19, 0.11)
UNSHARP_SAMPLE_FRAMES = len(UNSHARP_SAMPLE_DELAYS)
UNSHARP_ATTEMPTS = 3

# #1898: this first-launch workload is EXPECTED TO FAIL on current main until
# #1882 (the NanoKernel image sits inside usable guest RAM and is overwritten) and
# #1897 (VM-off boots take the failed-VM path) land.  The registry entry below
# only ANNOUNCES that prediction: it prints a banner before and after the run and
# copies itself into result.json.  It never changes the measured verdict or the
# exit code -- a FAIL still exits 1, a PASS still exits 0, INCONCLUSIVE still
# exits 4 -- because an expectation is not a measurement (HOW-WE-WORK: do not
# forge values), and a skipped or rescored FAIL would hide a regression that
# changes *how* the run fails.  The outcome words follow the jit-test QUARANTINE
# lane (`run.sh`): xfail = still fails as predicted, xpass = passed, go check
# the tracker.  Unlike that lane, this runner feeds no score, so there is nothing
# to exclude from one; the entry is purely additive.
#
# To retire it: set EXPECTED_FAILURE = None in the PR that meets #1898's exit
# criteria.  One PASS alone does not meet them (they ask for a pre-registered
# run set), which is why an unexpected pass only points at the tracker.
EXPECTED_FAILURE: dict[str, object] | None = {
    # Plain #N text, no "url": #1898 is in the private development archive, which public users
    # cannot open (#3646).
    "tracker": "#1898",
    "blockers": ["#1882", "#1897"],
    "since": "2026-09-23",
}
_BANNER_RULE = "!" * 76


PRIVATE_TIFF_ROOT_ENV = "NS_E2E_PHOTOSHOP_SHARED_ROOT"
PRIVATE_TIFF_NAME = "NewSheep Filter Bench.tif"
PRIVATE_TIFF_MAX_BYTES = 64 * 1024 * 1024


_AF0_LIVE = re.compile(r"\[UI-AUTH\] AF0-LIVE t_ms=\d+ phase=\d+ from=\w+ to=([0-9a-f]{4})")


# Document canvas interior for the 4096x4096 filter fixture at 6.25% zoom
# (256x256 image pixels inside the (69, 78)-(340, 349) document window,
# excluding the 15 px right/bottom scrollbars).
FILTER_CANVAS_BOX = (69, 78, 325, 334)
FILTER_CANVAS_SETTLE_TIMEOUT_S = 30.0
FILTER_CANVAS_POLL_INTERVAL_S = 0.5
# Each quadrant of the 256x256 canvas must have fewer than 25% pure-white
# (255, 255, 255) pixels before a frame counts as painted. Both unpainted
# newly-opened document windows (100% white) and half-repainted windows after
# Unsharp Mask dialog dismissal (right half 100% white while the watch cursor
# is up) fail this predicate, whereas the painted concentric-ring fixture has
# ~0% white in every quadrant. This check establishes paint completion and
# frame-to-frame stability for NewSheep Filter Bench.tif only; it does not
# establish mathematical filter accuracy or apply to predominantly white art.
FILTER_CANVAS_MAX_QUADRANT_WHITE = 0.25



def _parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Photoshop 7.0.1 smoke/lifecycle E2E runner.")
    parser.add_argument(
        "--coherent-vmon", action="store_true",
        help="Opt-in v02.28 Coherent Memory VM-on Photoshop lifecycle arm.")
    parser.add_argument(
        "--slot", type=int, default=None,
        help="Override emulator slot number (default: NS_E2E_SLOT or 3).")
    parser.add_argument(
        "--skip-document-use", action="store_true",
        help="Skip New/Fill/Close document edit in --coherent-vmon mode.")
    parser.add_argument(
        "--shared-slot", action="store_true",
        help="Run the functional VM-off smoke under an admitted parent with an available shared slot.")
    # Only the --coherent-vmon arm reads this; every other arm launches unchanged.
    native_nvram.add_argument(parser)
    return parser.parse_args([] if argv is None else argv)


def main(argv: list[str] | None = None) -> int:
    """Run the workload between expected-failure banners (#1898).

    The banners and result.json stamp are additive; the return value is exactly
    the measured exit code of ``_run_smoke``.
    """
    args = _parse_args(argv)
    coherent_vmon = bool(
        args.coherent_vmon or os.environ.get("NS_E2E_PHOTOSHOP_COHERENT_VMON") == "1")
    legacy_vmon = os.environ.get("NS_E2E_PHOTOSHOP_VMON") == "1"
    if coherent_vmon and legacy_vmon:
        print("FAIL: --coherent-vmon cannot be combined with legacy NS_E2E_PHOTOSHOP_VMON=1")
        return 1
    shared_slot = bool(getattr(args, "shared_slot", False))
    if shared_slot and os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV):
        print("FAIL: --shared-slot is not admitted in scored heartbeat-quiet children")
        return 2
    # Clean-disk preparation and VM-on arms never carry the VM-off #1898
    # first-launch prediction, so they get no banner.
    expected = (EXPECTED_FAILURE if not os.environ.get(
        "NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT") and
        not legacy_vmon and not coherent_vmon else None)
    if coherent_vmon and args.native_nvram == "on" and not native_nvram.wrapped():
        # Re-run this arm as the shared creator's child with the artifact directory pinned,
        # so the device bundle and the run's evidence share one directory and the bundle
        # lease is held for the whole boot (sse2e.native_nvram.wrap).
        try:
            artifacts = _artifact_path()
            os.environ["NS_E2E_PHOTOSHOP_ARTIFACT_DIR"] = str(artifacts)
            code = native_nvram.wrap(list(argv or []), Path(__file__).resolve(),
                                     artifacts / NATIVE_BUNDLE_DIR)
        except native_nvram.Unavailable as exc:
            return _native_unmeasured(artifacts, "on", str(exc))
        if native_nvram.refused(code):
            return _native_unmeasured(artifacts, "on", "native NVRAM creator refused the launch")
        return code
    run: dict[str, object] = {
        "expected_failure": expected,
        "coherent_vmon": coherent_vmon,
        "shared_slot": shared_slot,
        "slot_override": args.slot,
        "skip_document_use": args.skip_document_use,
        # Non-coherent arms never read a native mode: their launch stays byte-for-byte.
        "native_nvram": args.native_nvram if coherent_vmon else "off",
    }
    if expected is not None:
        print(_expected_failure_banner(expected, when="start"), flush=True)
    code: int | None = None
    try:
        code = _run_smoke(run)
        return code
    finally:
        if expected is not None:
            result = run.get("result")
            verdict = result.get("verdict") if isinstance(result, dict) else None
            print(_expected_failure_banner(expected, when="end", verdict=verdict,
                                           code=code), flush=True)


def _run_smoke(run: dict[str, object]) -> int:
    vmon = os.environ.get("NS_E2E_PHOTOSHOP_VMON") == "1"
    coherent_vmon = bool(
        run.get("coherent_vmon") or os.environ.get("NS_E2E_PHOTOSHOP_COHERENT_VMON") == "1")
    if coherent_vmon and vmon:
        print("FAIL: --coherent-vmon cannot be combined with legacy NS_E2E_PHOTOSHOP_VMON=1")
        return 1
    census_enabled = vmon and os.environ.get("NS_E2E_PHOTOSHOP_PROCESS_CENSUS") == "1"
    process_witness = None
    default_source = DEFAULT_DISK if DEFAULT_DISK.is_file() else LEGACY_DIRTY_DISK
    source = Path(os.environ.get(
        "NS_E2E_PHOTOSHOP_DISK", str(default_source))).resolve()
    if not source.is_file():
        print(f"FAIL: Photoshop source disk is absent: {source}")
        return 1
    if (vmon or coherent_vmon) and source != DEFAULT_DISK.resolve():
        print("FAIL: VM-on Photoshop arm requires the canonical Photoshop source disk")
        return 1
    clean_output_value = os.environ.get("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", "")
    clean_output = Path(clean_output_value).resolve() if clean_output_value else None
    if clean_output is not None and clean_output.exists():
        print(f"FAIL: clean Photoshop output already exists: {clean_output}")
        return 1
    artifacts = _artifact_dir()
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    work = Path(tempfile.mkdtemp(prefix="ns-photoshop701-"))
    media = clean_output if clean_output is not None else work / "system.dsk"
    scored_log_files = ExitStack()
    runner: SlotRunner | None = None
    private_tiff = None
    vnc: Vnc | None = None
    profile_client = None
    profile_active = False
    host_sample: phase_profile.HostSample | None = None
    binary: Path | None = None
    treatment_name = os.environ.get("NS_E2E_TREATMENT_ENV", "")
    treatment_value = os.environ.get("NS_E2E_TREATMENT_VALUE", "")
    selected_pool = os.environ.get("NS_JIT_BLOCK_POOL", "")
    if not selected_pool and treatment_name == "NS_JIT_BLOCK_POOL":
        selected_pool = treatment_value
    result: dict[str, object] = {
        "schema_version": 1,
        "source_disk": str(source),
        "source_sha256": file_sha256(source),
        "block_pool": selected_pool or "default",
        "treatment": ({"name": treatment_name, "value": treatment_value}
                      if treatment_name else None),
        "host_repair_dismissed": False,
        "arm": ("ROM 9.0.1 v02.27 x guest-authored VM on x Photoshop 9.2.2"
                if vmon else
                f"ROM v02.28 x Coherent VM-on x Photoshop 7.0.1 9.2.2 x native NVRAM "
                f"{run.get('native_nvram', 'off')}"
                if coherent_vmon else
                "NewWorld v02.28 Photoshop first-launch smoke"),
    }
    native: native_nvram.LaunchInputs | None = None
    if vmon:
        result["bounds_seconds"] = {
            "slot": VMON_SLOT_TIMEOUT, "finder": VMON_FINDER_TIMEOUT,
            "finder_uidump_after_ready": VMON_FINDER_UIDUMP_TIMEOUT,
            "photoshop_first_modal": float(os.environ.get(
                "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT", "75")),
            "photoshop_dialog_clear": PHOTOSHOP_DIALOG_CLEAR_TIMEOUT,
            "photoshop_quit_observation": VMON_QUIT_OBSERVATION_TIMEOUT,
        }
        result["bounds_reason"] = (
            "preregistered VM-on functional arm; Finder and Photoshop startup "
            "can exceed the v02.28 correctness bounds")
    elif coherent_vmon:
        result["bounds_seconds"] = {
            "slot": COHERENT_VMON_SLOT_TIMEOUT,
            "finder": COHERENT_VMON_FINDER_TIMEOUT,
            "photoshop_first_modal": float(os.environ.get(
                "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT", "75")),
            "photoshop_dialog_clear": PHOTOSHOP_DIALOG_CLEAR_TIMEOUT,
        }
    if run.get("expected_failure") is not None:
        result["expected_failure"] = dict(run["expected_failure"])
    run["result"] = result
    try:
        if coherent_vmon:
            native = native_nvram.launch_inputs(str(run.get("native_nvram", "off")))
            result["native_nvram"] = native.record()
        if census_enabled:
            result["process_census"] = {"enabled": True, "live_trap_return": "UNMEASURED"}
            if clean_output is not None:
                raise CensusUnmeasured("process census arm requires the Photoshop lifecycle route")
            if os.environ.get("NS_E2E_PHOTOSHOP_RELAUNCH") == "1":
                raise CensusUnmeasured("process census arm does not support the relaunch route")
        private_tiff = _prepare_private_tiff_root(vmon=vmon or coherent_vmon)
        if private_tiff is not None:
            result["private_tiff_transport"] = private_tiff
        if os.environ.get("NS_E2E_PHOTOSHOP_FILTER") == "1":
            generate_filter_fixture(FILTER_FIXTURE_HOST)
        if private_tiff is not None:
            _seal_private_tiff(private_tiff)
        if os.environ.get("NS_E2E_PHOTOSHOP_PROFILE") == "1":
            os.environ["NS_E2E_PHASE_PROFILE"] = "1"
        if os.environ.get("NS_E2E_PHOTOSHOP_FILTER_PROFILE") == "1":
            os.environ["NS_E2E_PHASE_PROFILE"] = "1"
        if os.environ.get("NS_E2E_PHOTOSHOP_LEDGER") == "1":
            os.environ["NS_E2E_PHASE_LEDGER"] = "1"
        if vmon or coherent_vmon:
            result["boot_admission"] = _shared_boot_admission()
        # #1198 made NewWorld's StartVM a VM-off stub by default, so a saved System
        # with Virtual Memory on (this benchmark disk's is) now shows two normal,
        # recoverable startup alerts -- "not enough Virtual Memory to continue
        # booting with extensions enabled" and "not enough memory to load all of
        # your extensions" -- instead of the prior unrecoverable crash. Nothing in
        # this harness clicked OK for them (`_await_ready`'s host-side fallback
        # only recognizes a completed Disk First Aid alert), so an unattended run
        # would sit on the first modal until the boot-ready timeout. Arm the
        # disk-repair machine's separately-gated ext-disabled-alert branch
        # (disk_repair_ext_ok_enabled() / ext_disabled_alert_is_confirmable() in
        # disk_repair.cpp / disk_repair_text.h) -- it is default-off so a real
        # user's VM warning is never silently dismissed. The default VM-off arm
        # boots a disposable disk clone headlessly, the diagnostic-reuse case
        # that gate was built for (#1151). See #1205.
        # Auto-OK is the VM-off StartVM-stub warning path. VM-on must expose
        # guest-authored startup alerts instead of silently dismissing them.
        # #3451: the VM-off arm pins the explicit hybrid opt-out (NS_M18_GUEST_VM_OFF=1).
        # Its profile is 256 MiB exact v02.28 Coherent, where the emulator's default is now
        # guest-controlled; this arm is the timing/regression baseline that carries the
        # #1898 first-launch prediction, so a default flip must not turn it into a VM-on run.
        # VM-on Photoshop is the --coherent-vmon arm.
        extra_env: dict[str, str] = (
            dict(VMON_EXTRA_ENV) if vmon else
            dict(COHERENT_VMON_EXTRA_ENV) if coherent_vmon else
            {"NS_M18_AUTO_OK_EXT_DIALOG": "1",
             "NS_UI_FOREGROUND_SNAPSHOT": "1",
             "NS_SHEEPSSL": "0",
             **vm_policy.PIN_HYBRID_ENV}
        )
        if os.environ.get(FILTER_BRIDGE_CENSUS_ENV) == "1":
            os.environ["NS_E2E_PHASE_LEDGER"] = "1"
            extra_env[BRIDGE_COUNTS_ENV] = "1"
        if private_tiff is not None:
            # Explicit guest-query intervention, only for the eligible VM-off
            # private-TIFF arm. The lexical scope below selects actual requests.
            extra_env["NS_UI_DIALOG_TEXT"] = "1"
        if census_enabled:
            # The bare census gate now refuses guest calls. Only the explicit
            # full, guest-owned mode has a returned live W29 receipt; a current-
            # only or host-pointer reply cannot license Photoshop Quit.
            extra_env["NS_UI_PROCESS_CENSUS"] = "1"
            extra_env["NS_UI_PROCESS_CENSUS_GUEST_FULL"] = "1"
            result["bounds_seconds"].update(
                process_safety_query=VMON_PROCESS_SAFETY_TIMEOUT,
                process_pre_quit=VMON_PROCESS_PRE_QUIT_TIMEOUT,
                process_post_quit_pair=VMON_PROCESS_POST_QUIT_TIMEOUT)
        # SlotRunner is the single owner of the scheduled treatment overlay.
        # Adding it here as extra_env as well records the same selector twice in
        # launch provenance, which makes an exact A/B arm look ambiguous even
        # though both values happen to agree.
        native_map_enabled = os.environ.get("NS_E2E_JIT_NATIVE_MAP") == "1"
        native_map_path = artifacts / "jit-native-map.tsv"
        if native_map_enabled:
            extra_env["NS_JIT_NATIVE_MAP"] = str(native_map_path)
        if os.environ.get("NS_E2E_PHOTOSHOP_ACE_TRACE") == "1":
            # Interpret and trace only the stable Adobe Color Engine window.
            # STEP-TRACE includes the live nonvolatile registers and saved
            # stack slots, allowing the producer to be found without globally
            # disabling chaining (which misses the Finder boot deadline).
            extra_env.update({
                # Begin at the first address reload after ACE's stvx. Earlier
                # slots are ordinary scratch data, not lookup addresses.
                # Captured failures take sibling ACE paths: one faults below
                # 0x1f2a2e80, while another reached lvewx at 0x1f2a2ee4.
                # Keep both in the same bounded interpreter/trace window.
                "NS_JIT_INTERP_RANGE": "1f2a2d00-1f2a2f80",
                "NS_M18_STEP_TRACE": "1f2a2d00-1f2a2f80",
                "NS_M18_STEP_ADDR_BAD": "1",
            })
        witnesses = _witness_overlays(extra_env)
        extra_env.update(witnesses)
        result["witnesses_requested"] = [
            {"name": name, "value": value} for name, value in witnesses.items()]
        _clone_disk(source, media)
        shared_slot = bool(run.get("shared_slot"))
        if shared_slot and os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV):
            raise RuntimeError("--shared-slot is not admitted in scored heartbeat-quiet children")
        work_ab = os.environ.get("NS_E2E_WORK_AB") == "1"
        if work_ab:
            extra_env["NS_READY_CPU"] = "1"
        shared_vmoff = shared_slot and not (vmon or coherent_vmon)
        shared_admission = shared_vmoff or work_ab
        slot_override = run.get("slot_override")
        env_slot = os.environ.get("NS_E2E_SLOT")
        slot = (int(slot_override) if slot_override is not None
                else int(env_slot) if env_slot is not None
                else (None if shared_admission else 3))
        runner = SlotRunner(
            media, dump_dir, slot,
            profile=(VMON_PROFILE if vmon else
                     COHERENT_VMON_PROFILE if coherent_vmon else PROFILE),
            timeout=(VMON_SLOT_TIMEOUT if vmon else
                     COHERENT_VMON_SLOT_TIMEOUT if coherent_vmon else 360),
            slot_exclusive=not (vmon or coherent_vmon or shared_admission),
            **({"functional_admission": True} if shared_admission else {}),
            extra_env=extra_env,
            # None unless the native arm is on, so an OFF launch is the legacy argv exactly.
            native=native if native is not None and native.mode == "on" else None,
            # Host clipboard contents are external mutable state
            # and can make Photoshop add an EOF warning to launch.
            emulator_args=("--mousebus", "adb", "--noclipboard", "true",
                           *_private_tiff_engine_args(private_tiff)),
        )
        if shared_vmoff:
            result["shared_slot"] = True
            result["boot_admission"] = runner.boot_admission
        elif work_ab:
            result["work_ab"] = True
            result["boot_admission"] = runner.boot_admission
        runner.scored_log_files = scored_log_files
        runner.start()
        if private_tiff is not None:
            _bind_private_tiff_launch(runner, private_tiff)
        _record_witness_provenance(runner, witnesses, result)
        if coherent_vmon:
            launch = runner.launch_metadata()
            launch_env = launch.get("env", "").split()
            required = tuple(f"{name}={value}"
                             for name, value in COHERENT_VMON_EXTRA_ENV.items())
            if (launch.get("profile") != COHERENT_VMON_PROFILE
                    or launch.get("timeout") != str(COHERENT_VMON_SLOT_TIMEOUT)
                    or any([value for value in launch_env
                            if value.startswith(req.split("=", 1)[0] + "=")] != [req]
                           for req in required)):
                raise RuntimeError(
                    "Coherent VM-on Photoshop launch omitted its exact profile/env arm")
            if f"NS_M18_ATA_IMAGE={media}" not in launch_env:
                raise RuntimeError("Coherent VM-on Photoshop launch omitted its private disk clone")
            for forbidden in ("NS_M18_AUTO_OK_EXT_DIALOG=", "NS_WP3=", "NS_M18_EDP_REDIRECT="):
                if any(value.startswith(forbidden) for value in launch_env):
                    raise RuntimeError(
                        f"Coherent VM-on Photoshop launch included forbidden {forbidden[:-1]}")
            if treatment_name and [value for value in launch_env
                                   if value.startswith(treatment_name + "=")] != [
                                       f"{treatment_name}={treatment_value}"]:
                raise RuntimeError("Coherent VM-on Photoshop launch omitted its scheduled treatment")
            result["coherent_vmon_provenance"] = {
                "profile": launch["profile"],
                "source_disk": str(source),
                "source_sha256": result["source_sha256"],
                "private_media": str(media),
                "launch_env": list(required),
                "guest_shadow": "unmeasured",
            }
        if vmon:
            launch = runner.launch_metadata()
            launch_env = launch.get("env", "").split()
            if census_enabled:
                for key in ("NS_UI_PROCESS_CENSUS", "NS_UI_PROCESS_CENSUS_GUEST_FULL"):
                    if [value for value in launch_env if value.startswith(key + "=")] != [
                            key + "=1"]:
                        raise CensusUnmeasured(f"launch lacks exactly {key}=1")
                if any(value.startswith("NS_UI_PROCESS_CENSUS_GUEST_PSN=")
                       for value in launch_env):
                    raise CensusUnmeasured("launch conflicts with current-only census mode")
            # #2210: NS_M18_VECTOR_LANE=0 left the vmon profile with the retired lane.
            required = ("NS_M18_GUEST_VM_OFF=0",
                        "NS_UI_AUTH=1", *(f"{name}={value}"
                        for name, value in VMON_EXTRA_ENV.items()))
            if census_enabled:
                required += ("NS_UI_PROCESS_CENSUS=1",
                             "NS_UI_PROCESS_CENSUS_GUEST_FULL=1")
            if launch.get("profile") != VMON_PROFILE or launch.get("timeout") != str(
                    VMON_SLOT_TIMEOUT) or any(
                    [value for value in launch_env
                     if value.startswith(required_value.split("=", 1)[0] + "=")]
                    != [required_value] for required_value in required):
                raise RuntimeError("VM-on Photoshop launch omitted its exact profile/env arm")
            if f"NS_M18_ATA_IMAGE={media}" not in launch_env:
                raise RuntimeError("VM-on Photoshop launch omitted its private disk clone")
            if any(value.startswith("NS_M18_AUTO_OK_EXT_DIALOG=")
                   for value in launch_env):
                raise RuntimeError("VM-on Photoshop launch enabled VM-off auto-dialog")
            if treatment_name and [value for value in launch_env
                                   if value.startswith(treatment_name + "=")] != [
                                       f"{treatment_name}={treatment_value}"]:
                raise RuntimeError("VM-on Photoshop launch omitted its scheduled treatment")
            result["vm_on_provenance"] = {
                "profile": launch["profile"],
                "source_disk": str(source),
                "source_sha256": result["source_sha256"],
                "private_media": str(media),
                "launch_env": list(required),
                "guest_shadow": "unmeasured",
            }
        vnc = session.attach_slot_console(
            runner, timeout=20.0, guarded=shared_vmoff,
            wait_fn=wait_for_port, vnc_factory=Vnc,
            missing_vnc_message="emulator did not expose VNC during boot",
        )
        ready_timeout = (VMON_FINDER_TIMEOUT if vmon else
                         COHERENT_VMON_FINDER_TIMEOUT if coherent_vmon else 240.0)
        if not drive._await_ready(runner, ready_timeout,
                                  vnc=vnc, artifacts=artifacts, stats=result):
            raise RuntimeError("NewWorld 9.2.2 did not reach settled Finder")
        if vmon:
            shadow_lines = [line for line in runner.log_text().splitlines()
                            if line.startswith("[NW-VM-SHADOW] INSTALLED ")]
            if not shadow_lines:
                raise RuntimeError("Finder reached without guest VM shadow publication")
            result["vm_on_provenance"]["guest_shadow"] = shadow_lines[-1]
        elif coherent_vmon:
            witnesses_ready = _verify_coherent_vmon_log(runner.log_text())
            result["coherent_vmon_provenance"]["guest_shadow"] = witnesses_ready["vm_shadow"]
            result["coherent_vmon_provenance"]["witnesses"] = witnesses_ready
        _capture_state(vnc, dump_dir, artifacts, "00-ready")
        if private_tiff is not None:
            # Backend A's current idle task need not own keyboard input. Limit
            # guest queries to this navigation witness; exceptions restore the
            # ordinary protocol for document/filter, VM-on and legacy helpers.
            with uidump.foreground_snapshots():
                _witness_private_tiff_unix(runner, vnc, artifacts, private_tiff)
        if clean_output is not None:
            vnc.close()
            vnc = None
            runner.request_shutdown()
            code = runner.wait(90.0)
            log = runner.read_scored_boot_log() if code == 0 else runner.log_text()
            if code != 0 or not drive.clean_shutdown(code, log):
                raise RuntimeError(
                    f"clean Photoshop disk preparation did not shut down cleanly (exit={code})")
            if runner.run_dir is not None:
                (artifacts / "boot.log").write_text(log)
            result["clean_shutdown"] = True
            result["clean_disk_output"] = str(clean_output)
            result["clean_disk_sha256"] = file_sha256(clean_output)
            _record_pass(runner, result)
            if coherent_vmon or vmon or PROFILE == "newworld-e2e-v0228":
                result["vm"] = _qualify_vm(log, vmon=coherent_vmon or vmon, source=source)
            result["bootLogReceipts"] = fast_path.receipts(
                log, runner="photoshop-smoke", best_effort_warning=True)
            with runner.scored_publication(artifacts, result) as stage:
                _write_result(stage, result)
            print(f"PASS: clean Photoshop benchmark disk prepared: {clean_output}")
            print(f"artifacts: {artifacts}")
            return 0
        # Let saved spatial windows finish restoring, then navigate by Finder
        # names. The productivity disk also contains AppleWorks, so persisted
        # window coordinates are deliberately not part of this workload.
        time.sleep(10.0)
        process_witness = _open_finder_path(
            runner, vnc, artifacts, PHOTOSHOP.folders, vm_on=vmon,
            on_actionable_desktop=(lambda: _process_census_safety(
                runner, vnc, artifacts, result["process_census"])) if census_enabled else None)
        _capture_state(vnc, dump_dir, artifacts, "01-app-folder")
        detailed_profile = os.environ.get("NS_E2E_PHOTOSHOP_PROFILE") == "1"
        ledger_enabled = os.environ.get("NS_E2E_PHOTOSHOP_LEDGER") == "1"
        profile_enabled = detailed_profile or ledger_enabled
        sample_seconds = int(os.environ.get("NS_E2E_HOST_SAMPLE_SECONDS", "0"))
        filter_sample_seconds = int(os.environ.get(
            "NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS", "0"))
        # Keep selection outside the measured interval. The semantic START and
        # wall clock below then mean Cmd-O -> first Photoshop modal exactly.
        vnc.type_text(PHOTOSHOP.app, delay=0.06)
        time.sleep(uidump.FINDER_SELECT_SETTLE)
        started = time.monotonic()
        since = scenario._nlines(runner)
        filter_profile_enabled = _filter_profile_requested()
        if (profile_enabled or filter_profile_enabled or sample_seconds or filter_sample_seconds or
                os.environ.get("NS_E2E_EXPERIMENT_ID")):
            binary, metadata, launch = _validate_provenance(runner)
            result["launch_provenance"] = {
                "binary": str(binary),
                "experiment": metadata,
                "launch": launch,
            }
        if sample_seconds:
            pid = runner._emulator_pid()
            process_command = phase_profile.validate_emulator_pid(pid, binary)
            host_sample = phase_profile.HostSample.start(
                pid, sample_seconds, artifacts / "host-sample.txt")
            result["host_sample"] = {
                "pid": pid,
                "process_command": process_command,
                "command": host_sample.command,
                "seconds": sample_seconds,
                "cache_generation_start": runner.log_text().count(
                    "block metadata pool full"),
            }
        if profile_enabled:
            profile_client, start_stats = _start_profile(runner)
            profile_active = True
            result["profile"] = {
                "start_generation": start_stats.get("cache_generation", ""),
                "mode": "detailed" if detailed_profile else "semantic-ledger-only",
            }
        sample_to_first_modal = (
            os.environ.get("NS_E2E_HOST_SAMPLE_TO_FIRST_MODAL") == "1")

        def freeze_first_modal_observers(first_modal_s: float) -> None:
            nonlocal host_sample, profile_active
            boundary = time.monotonic()
            # This guest APP transition is an independent first-UI witness.
            # A later Quit or shutdown failure must not turn it into a PASS.
            first_ui = next((line for line in runner.log_text().splitlines()[since:]
                             if (event := observe.parse_app(line)) is not None
                             and "Adobe Photoshop" in event.app and event.modal), None)
            if first_ui is None:
                raise RuntimeError("Photoshop first modal lacked its in-band APP witness")
            result["photoshop_first_ui"] = {
                "witness": first_ui, "elapsed_s": first_modal_s,
                "verdict": "OBSERVED",
            }
            _write_result(artifacts, result)
            print(f"OBSERVED: Photoshop first modal ({first_modal_s:.1f}s); "
                  "lifecycle verdict pending", flush=True)
            if host_sample is not None and sample_to_first_modal:
                # SIGINT tells sample to stop collecting immediately. Do not
                # wait for symbolization before freezing the emulation-thread
                # ledger, or that wait becomes false post-boundary CPU time.
                host_sample.request_boundary_stop()
            if profile_active and profile_client is not None:
                stop_stats = phase_profile.request_and_wait(
                    profile_client, phase_profile.PROFILE_STOP, "frozen")
                profile_active = False
                frozen = json.loads(phase_profile.read_frozen_profile(profile_client))
                (artifacts / "jit-phase-profile.json").write_text(
                    json.dumps(frozen, indent=2, sort_keys=True) + "\n")
                result["profile"]["stop_generation"] = stop_stats.get(
                    "cache_generation", "")
                result["profile"]["generation_stable"] = frozen.get(
                    "generationStable", False)
                result["profile"]["semantic_boundary"] = "first-modal"
                result["profile"]["boundary_elapsed_s"] = first_modal_s
            if host_sample is not None and sample_to_first_modal:
                host_sample.finish_boundary_stop()
                result["host_sample"]["ended_monotonic"] = host_sample.ended_monotonic
                result["host_sample"]["semantic_boundary"] = "first-modal"
                result["host_sample"]["boundary_elapsed_s"] = first_modal_s
                result["host_sample"]["cache_generation_end"] = runner.log_text().count(
                    "block metadata pool full")
                host_sample = None
            result["first_modal_observers_frozen_monotonic"] = boundary
        open_started = time.monotonic()
        vnc.key("super-o")
        launch_phases = _dismiss_default_color_dialog(
            runner, vnc, artifacts, since, freeze_first_modal_observers,
            phase_started=open_started, vm_on=vmon,
            launch_evidence=(result.setdefault("photoshop_launch_evidence", {})
                             if vmon else None))
        result.update(launch_phases)
        result["app_launch_s"] = (
            launch_phases["first_modal_s"] + launch_phases["dialogs_to_ready_s"])
        if host_sample is not None:
            host_sample.finish(timeout=5.0)
            result["host_sample"]["ended_monotonic"] = host_sample.ended_monotonic
            result["host_sample"]["cache_generation_end"] = runner.log_text().count(
                "block metadata pool full")
            host_sample = None
        if profile_active and profile_client is not None:
            stop_stats = phase_profile.request_and_wait(
                profile_client, phase_profile.PROFILE_STOP, "frozen")
            profile_active = False
            frozen = json.loads(phase_profile.read_frozen_profile(profile_client))
            (artifacts / "jit-phase-profile.json").write_text(
                json.dumps(frozen, indent=2, sort_keys=True) + "\n")
            result["profile"]["stop_generation"] = stop_stats.get(
                "cache_generation", "")
            result["profile"]["generation_stable"] = frozen.get(
                "generationStable", False)
        result["launch_s"] = time.monotonic() - started
        time.sleep(15.0)
        if runner.proc is None or runner.proc.poll() is not None:
            raise RuntimeError("emulator exited during the Photoshop liveness window")
        log = runner.log_text()
        if "SIGSEGV" in log:
            raise RuntimeError("Photoshop launch triggered SIGSEGV")
        _capture_state(vnc, dump_dir, artifacts, "04-live")
        use_document = (
            os.environ.get("NS_E2E_PHOTOSHOP_USE") == "1"
            or (coherent_vmon and not run.get("skip_document_use")
                and os.environ.get("NS_E2E_PHOTOSHOP_USE") != "0")
        )
        if use_document:
            document_use = (_exercise_document(
                runner, vnc, artifacts, binary, private_tiff=private_tiff)
                if private_tiff is not None else
                _exercise_document(runner, vnc, artifacts, binary))
            if isinstance(document_use, dict):
                result["filter_workload"] = document_use
            else:
                result["document_use_s"] = document_use
        result["quit_s"] = _quit_photoshop(
            runner, vnc, vm_on=vmon, artifacts=artifacts,
            evidence=(result.setdefault("photoshop_quit_evidence", {}) if vmon else None),
            process_witness=process_witness,
            driver=_make_driver(runner, vnc, artifacts))
        if private_tiff is not None and isinstance(result.get("filter_workload"), dict):
            result["filter_workload"]["endpoints"]["quit"] = {
                "status": "UI_QUIT_HELPER_RETURNED", "process_exit": "UNMEASURED: no PSN exit witness"}
        if process_witness is not None:
            result["quit_completion"] = "PROCESS_EXIT_WITNESSED"
        _capture_state(vnc, dump_dir, artifacts, "05-quit")
        if os.environ.get("NS_E2E_PHOTOSHOP_RELAUNCH") == "1":
            result["relaunch"] = _relaunch_to_first_ui(
                runner, vnc, artifacts, ledger_enabled, profile_client)
        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        log = runner.read_scored_boot_log() if code == 0 else runner.log_text()
        result["clean_shutdown"] = bool(code == 0 and drive.clean_shutdown(code, log))
        result["full_cache_flushes"] = log.count(
            "PPC-JIT-A64: block metadata pool full, flushing before compile")
        if runner.run_dir is not None:
            (artifacts / "boot.log").write_text(log)
            shutil.copy2(runner.run_dir / "launch", artifacts / "launch")
            shutil.copy2(runner.run_dir / "prefs", artifacts / "prefs")
        if not result["clean_shutdown"]:
            raise RuntimeError(f"Photoshop lifecycle did not shut down cleanly (exit={code})")
        # Retain the observed decision even when a later document or native
        # NVRAM witness fails before PASS qualification.
        result["vm"] = vm_policy.read(log).to_dict()
        if (not coherent_vmon and not vmon and PROFILE != "newworld-e2e-v0228"
                and result["vm"]["policy"] not in (None, vm_policy.HYBRID)):
            raise RuntimeError(f"VM-off Photoshop arm ran policy={result['vm']['policy']}")
        if coherent_vmon:
            witnesses_final = _verify_coherent_vmon_log(log)
            result["coherent_vmon_provenance"]["guest_shadow"] = witnesses_final["vm_shadow"]
            result["coherent_vmon_provenance"]["witnesses"] = witnesses_final
            result["dserr_clean"] = True
            assert native is not None
            _coherent_native_check(native, log, result)
        if private_tiff is not None and os.environ.get("NS_E2E_PHOTOSHOP_FILTER") == "1":
            _verify_private_tiff_rgb(private_tiff, FILTER_FIXTURE_HOST)
            if isinstance(result.get("filter_workload"), dict):
                result["filter_workload"]["endpoints"].update(
                    shutdown={"status": "AUTHENTIC_CLEAN_SHUTDOWN_OBSERVED", "exit": code},
                    nonpersistence={"status": "DECODED_RGB_IDENTICAL_AFTER_CLEAN_SHUTDOWN"})
        if native_map_enabled:
            sample_targets: list[tuple[Path, Path, dict[str, object]]] = []
            if sample_seconds:
                sample_targets.append((
                    artifacts / "host-sample.txt",
                    artifacts / "jit-native-attribution.json",
                    result,
                ))
            if filter_sample_seconds:
                filter_result = result.get("filter_workload")
                if not isinstance(filter_result, dict):
                    raise RuntimeError(
                        "filter host sample completed without filter workload evidence")
                sample_targets.append((
                    artifacts / "host-filter-sample.txt",
                    artifacts / "jit-filter-native-attribution.json",
                    filter_result,
                ))
            if not sample_targets:
                raise RuntimeError(
                    "NS_E2E_JIT_NATIVE_MAP requires a launch or filter host sample")
            for sample_path, output_path, owner in sample_targets:
                attribution = jit_native_map.write_attribution(
                    sample_path, native_map_path, output_path)
                if attribution["map_generation"] != result["full_cache_flushes"]:
                    raise RuntimeError(
                        "JIT native map generation does not match the sampled generation")
                owner["jit_native_attribution"] = attribution
        if private_tiff is not None and os.environ.get("NS_E2E_PHOTOSHOP_FILTER") == "1":
            _defer_private_filter_evidence(result, private_tiff, artifacts)
        _record_pass(runner, result)
        if coherent_vmon or vmon or PROFILE == "newworld-e2e-v0228":
            result["vm"] = _qualify_vm(log, vmon=coherent_vmon or vmon, source=source)
        result["bootLogReceipts"] = fast_path.receipts(
            log, runner="photoshop-smoke", best_effort_warning=True)
        if work_ab or "[READY-WORK]" in log:
            result["work_counts"] = work_count.collect_boot_work_metrics(log)
        with runner.scored_publication(artifacts, result) as stage:
            _write_result(stage, result)
        print(f"PASS: Photoshop 7.0.1 first launch ({result['launch_s']:.2f}s, "
              f"flushes={result['full_cache_flushes']})")
        print(f"artifacts: {artifacts}")
        return 0
    except native_nvram.Unavailable as exc:
        result["error"] = str(exc)
        result["verdict"] = "UNMEASURED"
        if runner is not None:
            log = runner.report_log(result)
            if log is not None:
                _record_failure_log(artifacts, result, log)
        _write_result(artifacts, result)
        print(f"UNMEASURED: Photoshop 7.0.1 Coherent VM-on: {exc}")
        print(f"artifacts: {artifacts}")
        return 4
    except Exception as exc:
        result["error"] = str(exc)
        if isinstance(exc, TimeoutError) and getattr(exc, "private_unix_refusal", None):
            result["error"] += f"; {exc.private_unix_refusal}"
        result["verdict"] = ("INCONCLUSIVE" if isinstance(
            exc, (BootAdmissionError, QuitCompletionUnmeasured, CensusUnmeasured,
                  ReadinessUnmeasured, FilterEvidenceUnmeasured, ocr.OcrUnmeasured)) else "FAIL")
        if isinstance(exc, ocr.OcrUnmeasured):
            result["ocr_unmeasured"] = str(exc)
        if isinstance(exc, ReadinessUnmeasured):
            result["readiness_timeout"] = str(exc)
        if isinstance(exc, FilterEvidenceUnmeasured):
            result["filter_evidence_unmeasured"] = {"reason": str(exc), "tracker": "#3081"}
        if isinstance(exc, BootAdmissionError):
            result["admission_refusal"] = str(exc)
        if isinstance(exc, (QuitCompletionUnmeasured, CensusUnmeasured)):
            result["quit_completion"] = "UNMEASURED"
            result["shutdown"] = "NOT_ATTEMPTED"
        if isinstance(exc, CensusUnmeasured):
            result["process_census_refusal"] = str(exc)
        if runner is not None:
            # #1876: this path runs exactly when the guest may already have
            # exited, so it must never raise.  report_log settles a finished
            # run against its pinned lease, records the wrapper's EXIT=/
            # TIMED_OUT=, and turns a genuine lease refusal into INCONCLUSIVE.
            log = runner.report_log(result)
            if log is not None:
                _record_failure_log(artifacts, result, log)
        _write_result(artifacts, result)
        if result["verdict"] == "INCONCLUSIVE":
            reason = result.get("lease_refusal", result.get("admission_refusal", str(exc)))
            print(f"INCONCLUSIVE: Photoshop 7.0.1 first launch: {reason} "
                  f"(after: {exc})")
            print(f"artifacts: {artifacts}")
            return 4
        outcome = result.get("slot_outcome")
        suffix = (f" (slot EXIT={outcome['exit']} TIMED_OUT={int(outcome['timed_out'])})"
                  if isinstance(outcome, dict) else "")
        print(f"FAIL: Photoshop 7.0.1 first launch: {result['error']}{suffix}")
        print(f"artifacts: {artifacts}")
        return 1
    finally:
        if host_sample is not None:
            host_sample.terminate()
        if profile_active and profile_client is not None:
            try:
                phase_profile.request_and_wait(
                    profile_client, phase_profile.PROFILE_STOP, "frozen")
            except Exception:
                pass
        (artifacts / ".boot-repair-probe.png").unlink(missing_ok=True)
        if vnc is not None:
            vnc.close()
        if runner is not None:
            runner.terminate()
            if "error" in result:
                receipts = fast_path.journey_receipts(runner, runner="photoshop-smoke")
                # Teardown can flush the decisive crash/profiler diagnostics.
                # Refresh failure artifacts after the wrapper has actually
                # exited instead of preserving only its pre-TERM prefix.
                log = runner.report_log(result, refresh=True)
                if log is not None:
                    _record_failure_log(artifacts, result, log)
                _write_result(artifacts, result)
                fast_path.publish_journey_receipts(artifacts, result, receipts)
        shutil.rmtree(work, ignore_errors=True)
        scored_log_files.close()


__all__ = [
    "BootAdmissionError",
    "LeaseBoundClient",
    "LifecycleLeaseError",
    "REQUIRE_HEARTBEAT_QUIET_ENV",
    "SlotRunner",
    "UNSET_TREATMENT_VALUE",
    "_ancestor_pids",
    "_shared_boot_admission",
    "file_sha256",
    "main",
    "treatment_from_environment",
    "wait_for_port",
]

session.install_shim_module(__name__, session, frozenset({
    "BootAdmissionError",
    "LeaseBoundClient",
    "LifecycleLeaseError",
    "REQUIRE_HEARTBEAT_QUIET_ENV",
    "SlotRunner",
    "UNSET_TREATMENT_VALUE",
    "_ancestor_pids",
    "_shared_boot_admission",
    "file_sha256",
    "treatment_from_environment",
    "wait_for_port",
}))


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
