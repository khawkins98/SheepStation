"""Stage module extracted from run_photoshop_smoke.py (#98 5C / #156)."""

from __future__ import annotations

from contextlib import ExitStack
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

_SMOKE_OWNER: Any = None


def register_smoke_owner(mod: Any) -> None:
    """Bind the active run_photoshop_smoke module so test monkeypatches apply."""
    global _SMOKE_OWNER
    if mod.__name__ == "run_photoshop_smoke" or _SMOKE_OWNER is None:
        _SMOKE_OWNER = mod


def _s() -> Any:
    return _SMOKE_OWNER if _SMOKE_OWNER is not None else sys.modules[__name__]



HERE = Path(__file__).resolve().parents[1]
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


def unsharp_settings(value: str | None) -> dict[str, str]:
    """Parse ``amount/radius/threshold``. Unset keeps the gate's 50/1.0/0.

    docs/BENCHMARKS.md times 150/5.0/0. The two are different workloads, so a result always
    records the settings it used and the OCR check still has to read them back.
    """
    if not value:
        return {"amount": "50", "radius": "1.0", "threshold": "0"}
    match = re.fullmatch(r"(\d{1,3})/(\d{1,3}\.\d)/(\d{1,3})", value)
    if match is None:
        raise ValueError(f"NS_E2E_PHOTOSHOP_UNSHARP must look like 150/5.0/0, not {value!r}")
    return dict(zip(("amount", "radius", "threshold"), match.groups()))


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



def _witness_overlays(extra_env: dict[str, str]) -> dict[str, str]:
    """Validate the explicit JSON list before cloning media or starting a slot."""
    raw = os.environ.get(_s().WITNESS_ENV, "")
    try:
        entries = json.loads(raw) if raw else []
    except ValueError as exc:
        raise RuntimeError("witness overlays must be a JSON list of NAME=VALUE strings") from exc
    if not isinstance(entries, list) or len(entries) > _s().MAX_WITNESSES:
        raise RuntimeError(f"witness overlays must be a list of at most {_s().MAX_WITNESSES} entries")
    if entries and os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV):
        # The A/A and A/B scheduler marks its observer-free scored children with
        # this internal contract. Diagnostic forwarding cannot qualify timing.
        raise RuntimeError("witness overlays are not admitted in scored heartbeat-quiet children")
    treatment = treatment_from_environment()
    witnesses: dict[str, str] = {}
    for entry in entries:
        if not isinstance(entry, str) or "=" not in entry:
            raise RuntimeError("witness overlay must be a NAME=VALUE string")
        name, value = entry.split("=", 1)
        if name not in _s().WITNESS_NAMES:
            raise RuntimeError(f"unsupported or reserved witness name: {name!r}")
        if not value or any(char.isspace() or ord(char) < 32 or ord(char) == 127
                            for char in value) or value == UNSET_TREATMENT_VALUE:
            raise RuntimeError(f"invalid witness value for {name}")
        if name in witnesses or name in extra_env or (treatment and name == treatment[0]):
            raise RuntimeError(f"witness overlay has conflicting or duplicate owner: {name}")
        witnesses[name] = value
    return witnesses


def _record_witness_provenance(runner: SlotRunner, witnesses: dict[str, str],
                               result: dict[str, object]) -> None:
    if not witnesses:
        return
    launch = runner.launch_metadata()
    launch_env = launch.get("env", "").split()
    treatment = treatment_from_environment()
    for name, value in witnesses.items():
        if [item for item in launch_env if item.startswith(name + "=")] != [f"{name}={value}"]:
            raise RuntimeError(f"launch lacks exactly one requested witness: {name}")
    if treatment:
        name, value = treatment
        expected = [] if value == UNSET_TREATMENT_VALUE else [f"{name}={value}"]
        if [item for item in launch_env if item.startswith(name + "=")] != expected:
            raise RuntimeError("witness launch conflicts with the scheduled treatment")
    # Only the lease-bound launch record earns 'applied'; requested overlays on
    # an invalid or absent launch remain unmeasured rather than alleged outputs.
    result["witness_provenance"] = {
        "profile": launch.get("profile", ""),
        "launch_env": launch["env"],
        "applied": [{"name": name, "value": value} for name, value in witnesses.items()],
    }


class FilterEvidenceUnmeasured(RuntimeError):
    """Functional endpoints completed, but no independent private pixel oracle exists."""


class ReadinessUnmeasured(RuntimeError):
    """A post-READY readiness bound expired with no guest-error evidence (#2314).

    The wait already raises FAIL on a non-zero DSErrCode sample, a blocking
    dialog or a dead lease, so reaching the bound means the guest was not seen
    to fail; it was only slower than the bound (W-runs on a load5~29 host took
    >360 s). Plain terms: a timeout alone is a censored observation, not a
    guest FAIL (HOW-WE-WORK: do not infer a regression from elapsed time).
    """


class QuitCompletionUnmeasured(RuntimeError):
    """UI observations cannot authenticate the Photoshop process's exit."""


def _decoded_tiff_rgb(path: Path):
    import hashlib
    with Image.open(path) as image:
        if image.size != (4096, 4096):
            raise RuntimeError("private Photoshop TIFF decoded dimensions changed")
        rgb = image.convert("RGB")
        return {"dimensions": list(rgb.size), "mode": "RGB",
                "sha256": hashlib.sha256(rgb.tobytes()).hexdigest()}


def _verify_private_tiff_rgb(transport, path: Path):
    before = transport.get("decoded_rgb_before")
    if before is None:
        raise RuntimeError("private Photoshop TIFF has no pre-open decoded RGB fingerprint")
    after = _s()._decoded_tiff_rgb(path)
    transport.update(decoded_rgb_after=after, decoded_rgb_unchanged=(after == before),
                     post_shutdown_fixture_sha256=file_sha256(path))
    # Photoshop may legitimately rewrite container metadata; only decoded pixel
    # identity establishes that closing with discard did not persist the filter.
    if after != before:
        raise RuntimeError("private Photoshop discard persisted changed decoded TIFF pixels")


def _private_filter_pixel_evidence(before_path, after_path):
    # The known missing independent oracle is a capability limitation (#3081),
    # not a reason to skip the workflow or call arbitrary changed pixels a PASS.
    # Required capture/read errors still propagate; only pixel qualification is
    # deferred, irrespective of whether these diagnostic numbers are high/low.
    with Image.open(before_path) as before_image, Image.open(after_path) as after_image:
        if before_image.size != (640, 480) or after_image.size != (640, 480):
            raise _s().ReadinessUnmeasured("private filter pixel captures disagree with supported viewport geometry")
        before = before_image.convert("RGB").crop((69, 78, 340, 349))
        after = after_image.convert("RGB").crop((69, 78, 340, 349))
        diff = ImageChops.difference(before, after)
        stat = ImageStat.Stat(diff)
        rms = (sum(value * value for value in stat.rms) / 3.0) ** 0.5
        changed = sum(1 for pixel in diff.get_flattened_data() if any(channel for channel in pixel))
        fraction = changed / (diff.width * diff.height)
    return {"status": "UNMEASURED", "tracker": "#3081", "scope": "DIAGNOSTIC_ONLY",
            "reason": "independent faithful render/pixel oracle unavailable",
            "diagnostic_pixel_rms": rms, "diagnostic_changed_fraction": fraction,
            "region": [69, 78, 340, 349],
            "qualification": "no private positive pixel oracle exists; no env/config bypass"}


def _defer_private_filter_evidence(result, transport, artifacts):
    """Issue the established unknown only after all real endpoint checks passed."""
    if result.get("error") is not None or result.get("lease_refusal") is not None:
        raise RuntimeError("private render deferral cannot replace an earlier terminal cause")
    workload = result.get("filter_workload")
    if not isinstance(workload, dict):
        raise RuntimeError("private filter mode lacks expected completed filter workload evidence")
    pixel = workload.get("pixel_evidence")
    render = transport.get("render_evidence")
    if (not isinstance(pixel, dict) or pixel.get("status") != "UNMEASURED"
            or pixel.get("scope") != "DIAGNOSTIC_ONLY" or pixel.get("tracker") != "#3081"
            or not isinstance(render, dict) or render.get("status") != "UNMEASURED"
            or render.get("tracker") != "#3081" or not render.get("samples")):
        raise RuntimeError("private filter mode lacks explicit deferred render/pixel evidence")
    for key in ("last_frame", "last_context"):
        name = render.get(key)
        if not isinstance(name, str) or not (artifacts / name).is_file():
            raise RuntimeError("private filter mode lost its required baseline capture/context")
    endpoints = workload.get("endpoints", {})
    required = {"settings": "STRICT_SAME_FRAME_SETTINGS_OBSERVED",
                "filter_dialog_completion": "QUALIFIED_COMPLETION_OBSERVED",
                "discard": "QUALIFIED_FIXTURE_ABSENCE_OBSERVED",
                "quit": "UI_QUIT_HELPER_RETURNED",
                "shutdown": "AUTHENTIC_CLEAN_SHUTDOWN_OBSERVED",
                "nonpersistence": "DECODED_RGB_IDENTICAL_AFTER_CLEAN_SHUTDOWN"}
    if any(not isinstance(endpoints.get(key), dict) or endpoints[key].get("status") != status
           for key, status in required.items()):
        raise RuntimeError("private filter mode has incomplete functional endpoint evidence")
    if workload.get("settings") != dict(_s().UNSHARP_SETTINGS):
        raise RuntimeError("private filter mode lacks strict benchmark settings")
    if result.get("clean_shutdown") is not True:
        raise RuntimeError("private filter mode did not authenticate clean shutdown")
    if (transport.get("decoded_rgb_unchanged") is not True
            or not isinstance(transport.get("decoded_rgb_before"), dict)
            or transport.get("decoded_rgb_before") != transport.get("decoded_rgb_after")):
        raise RuntimeError("private filter mode did not prove decoded TIFF nonpersistence")
    raise _s().FilterEvidenceUnmeasured(
        "private Photoshop functional endpoints completed; independent render/pixel fidelity remains UNMEASURED (#3081)")


def _filter_profile_requested() -> bool:
    return (os.environ.get("NS_E2E_PHOTOSHOP_FILTER_PROFILE") == "1"
            or os.environ.get(FILTER_BRIDGE_CENSUS_ENV) == "1")


def _artifact_path() -> Path:
    requested = os.environ.get("NS_E2E_PHOTOSHOP_ARTIFACT_DIR", "")
    path = Path(requested).resolve() if requested else (
        HERE / "artifacts" / f"newworld-photoshop701-{_s().time.strftime('%Y%m%d-%H%M%S')}")
    root = (HERE / "artifacts").resolve()
    if path == root or root not in path.parents:
        raise RuntimeError(f"Photoshop artifact path escaped {root}: {path}")
    return path


def _artifact_dir() -> Path:
    path = _s()._artifact_path()
    # Under the native NVRAM creator (#3422 A) the parent already made this directory for
    # the device bundle alone; any other pre-existing content is still refused.
    wrapped_fresh = (_s().native_nvram.wrapped() and path.is_dir()
                     and [p.name for p in path.iterdir()] == [NATIVE_BUNDLE_DIR])
    path.mkdir(parents=True, exist_ok=wrapped_fresh)
    return path


def _parse_unsharp_settings(text: str) -> dict[str, str]:
    """Extract the OCR-visible fields used as a settings guard."""
    amount = re.search(r"Amount:\s*\[?\s*([0-9]+)", text, re.I)
    radius = re.search(r"Radius:\s*\[?\s*([0-9]+(?:[.,][0-9]+)?)", text, re.I)
    threshold = re.search(r"Threshold:\s*\[?\s*([0-9]+)", text, re.I)
    return {
        "amount": amount.group(1) if amount else "",
        "radius": radius.group(1).replace(",", ".") if radius else "",
        "threshold": threshold.group(1) if threshold else "",
    }


def _write_unsharp_sampling_evidence(artifacts: Path, expected: dict[str, str],
                                     samples: list[dict[str, object]],
                                     matched: dict[str, object] | None,
                                     diagnostics: dict[str, object] | None = None) -> None:
    """Retain every settings-guard read so the caret-phase claim is checkable.

    The ticket asks for a frame showing the Threshold value unobstructed,
    captured without a retype between observations. This names which sample
    that was, so the artifact answers the question without re-reading OCR
    text by hand.
    """
    destination = artifacts / "08-unsharp-settings-sampling.json"
    temporary = destination.with_suffix(".json.partial")
    # Partial checkpoints must not destroy the previous complete JSON if the
    # driver is interrupted during a write. One sibling bounds retained state.
    temporary.write_text(json.dumps({
        "expected": expected,
        "frames_per_attempt": _s().UNSHARP_SAMPLE_FRAMES,
        "sample_delays_seconds": list(_s().UNSHARP_SAMPLE_DELAYS),
        "max_attempts": _s().UNSHARP_ATTEMPTS,
        "matched": matched,
        "samples": samples,
        **({"diagnostics": diagnostics} if diagnostics is not None else {}),
    }, indent=2) + "\n")
    temporary.replace(destination)


def _record_failure_log(artifacts: Path, result: dict[str, object], log: str) -> None:
    result["sigsegv"] = "SIGSEGV" in log
    # #1884/#1882: separate "the guest branched to a PC with no host page" from a generic
    # emulator fault. None is absence of the named line, not proof of a non-wild crash.
    result["guest_fetch_fault"] = _s().observe.guest_fetch_fault(log)
    result["full_cache_flushes"] = log.count(
        "PPC-JIT-A64: block metadata pool full, flushing before compile")
    vmon = result.get("vm_on_provenance")
    if isinstance(vmon, dict):
        shadow_lines = [line for line in log.splitlines()
                        if line.startswith("[NW-VM-SHADOW] INSTALLED ")]
        if shadow_lines:
            vmon["guest_shadow"] = shadow_lines[-1]
    coherent_prov = result.get("coherent_vmon_provenance")
    if isinstance(coherent_prov, dict):
        lines = log.splitlines()
        declined = [line for line in lines if line.startswith("[XLATE] VM-SHADOW DECLINED ")]
        if declined:
            coherent_prov["guest_shadow"] = declined[-1]
        coherent_prov["af0_transitions"] = [m.group(1) for m in _s()._AF0_LIVE.finditer(log)]
    (artifacts / "emulator.log").write_text(log)


def _qualify_vm(log: str, *, vmon: bool, source: Path) -> dict:
    # Both admitted VM-on profiles explicitly request =0. Only the canonical
    # benchmark medium has a known VM request; private inputs can save VM off.
    policy = _s().vm_policy.GUEST_CONTROLLED if vmon else _s().vm_policy.HYBRID
    pin = "NS_M18_GUEST_VM_OFF=0" if vmon else _s().vm_policy.PIN_HYBRID_ASSIGNMENT
    failures = _s().vm_policy.policy_failures(
        log, expect=policy, disk_asks_for_vm=True if source == _s().DEFAULT_DISK.resolve() else None)
    evidence = _s().vm_policy.read(log)
    if evidence.policy_source != pin:
        failures.append(f"expected source={pin}, got {evidence.policy_source}")
    if failures:
        raise RuntimeError("VM policy qualification failed: " + "; ".join(failures))
    return evidence.to_dict()


def _record_pass(runner: SlotRunner, result: dict[str, object]) -> None:
    """Give PASS the same ``verdict``/``slot_outcome`` keys as the failure paths.

    Called only after the relay has been waited on, so the wrapper's EXIT= is
    normally available.  An unavailable outcome is omitted, never inferred; a
    lease refusal here raises into the failure path, which reports it as
    INCONCLUSIVE rather than scoring a PASS whose ownership was lost.
    """
    outcome = runner.slot_outcome()
    if outcome is not None:
        result["slot_outcome"] = outcome
    result["verdict"] = "PASS"


def _clone_disk(source: Path, output: Path) -> None:
    try:
        _s().session.clone_disk(source, output, allow_full_copy=False)
    except _s().session.CloneRefused as exc:
        raise RuntimeError(f"could not clone Photoshop disk: {exc}") from None


def _canvas_quadrant_white_fractions(
    image: Image.Image,
    box: tuple[int, int, int, int] = FILTER_CANVAS_BOX,
) -> tuple[float, float, float, float]:
    """Return pure-white (255,255,255) pixel fractions for the 4 quadrants of box."""
    x0, y0, x1, y1 = box
    mid_x = (x0 + x1) // 2
    mid_y = (y0 + y1) // 2
    rgb = image.convert("RGB")
    fractions: list[float] = []
    for qbox in (
        (x0, y0, mid_x, mid_y),
        (mid_x, y0, x1, mid_y),
        (x0, mid_y, mid_x, y1),
        (mid_x, mid_y, x1, y1),
    ):
        crop = rgb.crop(qbox)
        pixels = list(crop.get_flattened_data())
        white = sum(1 for px in pixels if px == (255, 255, 255))
        fractions.append(white / len(pixels) if pixels else 1.0)
    return (fractions[0], fractions[1], fractions[2], fractions[3])


def _filter_canvas_is_painted(
    image: Image.Image,
    box: tuple[int, int, int, int] = FILTER_CANVAS_BOX,
    max_quadrant_white: float = FILTER_CANVAS_MAX_QUADRANT_WHITE,
) -> bool:
    """True when every quadrant of the fixture canvas is below the blank-white ceiling."""
    return all(
        frac < max_quadrant_white
        for frac in _s()._canvas_quadrant_white_fractions(image, box)
    )


def _capture_settled_filter_canvas(
    runner: SlotRunner,
    vnc: Vnc,
    artifacts: Path,
    stem: str,
    *,
    box: tuple[int, int, int, int] = FILTER_CANVAS_BOX,
    timeout: float = FILTER_CANVAS_SETTLE_TIMEOUT_S,
    poll_interval: float = FILTER_CANVAS_POLL_INTERVAL_S,
    max_quadrant_white: float = FILTER_CANVAS_MAX_QUADRANT_WHITE,
) -> dict[str, object]:
    """Wait until the document canvas finishes painting and stabilizes across two frames.

    Technical: macOS 9 creates the document window (and dismisses the Unsharp Mask
    dialog) before Photoshop's QuickDraw repaint finishes. Capturing immediately or
    after a short blind sleep previously caught 100% white unpainted frames
    (06-filter-source.png) or half-repainted dialog rects with an active watch
    cursor (09-filter-result.png), turning pixel_rms/changed_fraction into a
    capture-timing artifact (#3081).
    Plain: keep polling until every quadrant of the image canvas is painted AND two
    consecutive captures match pixel-for-pixel, then save the matching UI dump.
    """
    started = _s().time.monotonic()
    deadline = started + timeout
    png_path = artifacts / f"{stem}.png"
    prev_crop_bytes: bytes | None = None
    last_max_white = 1.0
    samples = 0
    while True:
        if not runner.is_running():
            raise RuntimeError(
                f"emulator exited while waiting for {stem} canvas to settle")
        vnc.capture(str(png_path))
        samples += 1
        with Image.open(png_path) as image:
            quadrants = _s()._canvas_quadrant_white_fractions(image, box)
            last_max_white = max(quadrants)
            painted = all(frac < max_quadrant_white for frac in quadrants)
            crop_bytes = image.convert("RGB").crop(box).tobytes()
        if painted and prev_crop_bytes is not None and crop_bytes == prev_crop_bytes:
            snap = _s().uidump.snapshot(runner.dump_dir, timeout=5.0)
            (artifacts / f"{stem}.json").write_text(
                json.dumps(snap.raw, indent=2) + "\n")
            (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
            return {
                "samples": samples,
                "settle_s": _s().time.monotonic() - started,
                "quadrant_white_max": last_max_white,
            }
        # Only a painted frame can anchor stability; two identical unpainted
        # white frames must never count as settled.
        prev_crop_bytes = crop_bytes if painted else None
        remaining = deadline - _s().time.monotonic()
        if remaining <= 0:
            raise RuntimeError(
                f"{stem} canvas did not finish painting and settle within "
                f"{timeout:g}s (last max_quadrant_white={last_max_white:.3f}, "
                f"samples={samples})")
        _s().time.sleep(min(poll_interval, remaining))


def _expected_failure_outcome(verdict: object) -> str:
    """Name how a verdict relates to the registered prediction (shared rule, #2058)."""
    return _s().expected_failure.outcome(verdict)


def _write_result(artifacts: Path, result: dict[str, object]) -> None:
    """Write result.json, stamping the expected-failure outcome from the verdict.

    The stamp is derived from ``verdict`` at write time and never feeds back
    into it.
    """
    expected = result.get("expected_failure")
    if isinstance(expected, dict):
        expected["outcome"] = _s()._expected_failure_outcome(result.get("verdict"))
    (artifacts / "result.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n")


def _expected_failure_banner(expected: dict[str, object], *, when: str,
                             verdict: object = None, code: int | None = None) -> str:
    """Return the loud, grep-able expected-failure banner for one run edge."""
    return _s().expected_failure.banner(
        expected, target="make e2e-newworld-photoshop-vmoff (Photoshop 7.0.1 first launch)",
        when=when, verdict=verdict, code=code)


def _native_unmeasured(artifacts: Path, mode: str, reason: str) -> int:
    """The native arm could not be set up: UNMEASURED with the remedy, never PASS."""
    artifacts.mkdir(parents=True, exist_ok=True)
    _s()._write_result(artifacts, {"schema_version": 1, "verdict": "UNMEASURED",
                              "arm": "ROM v02.28 x Coherent VM-on x Photoshop 7.0.1 9.2.2",
                              "native_nvram": {"mode": mode}, "error": reason})
    print(f"UNMEASURED: Photoshop 7.0.1 Coherent VM-on: {reason}")
    print(f"artifacts: {artifacts}")
    return 4


def _coherent_native_check(native: native_nvram.LaunchInputs, log: str,
                           result: dict[str, object]) -> None:
    """Apply the native arm witnesses after the clean shutdown (#3422 A).

    Technical: ON needs the engine's `[NVRAM-NATIVE-WIRE] OWNER admitted` line in this boot
    log and a valid selected bank in the stopped Store (independent nvram_storage decoder);
    OFF needs no wire line. An unproven arm or unreadable Store raises Unavailable
    (UNMEASURED); a readable Store with no valid bank is a product FAIL. Plain: the run is
    called a pass only if the log proves the Mac really used its NVRAM device.
    """
    record: dict[str, object] = {**native.record(),
                                 "witness": _s().native_nvram.witness(log, native.mode)}
    result["native_nvram"] = record
    witness = record["witness"]
    assert isinstance(witness, dict)
    if not witness["ok"]:
        raise _s().native_nvram.Unavailable(str(witness["reason"]))
    if native.mode == "on":
        store = _s().native_nvram.store_witness(native)
        record["store"] = store
        if not store["ok"]:
            if store["readable"]:
                raise RuntimeError(f"native NVRAM: {store['reason']}")
            raise _s().native_nvram.Unavailable(str(store["reason"]))
