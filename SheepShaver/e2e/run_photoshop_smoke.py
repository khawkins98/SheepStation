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


def _witness_overlays(extra_env: dict[str, str]) -> dict[str, str]:
    """Validate the explicit JSON list before cloning media or starting a slot."""
    raw = os.environ.get(WITNESS_ENV, "")
    try:
        entries = json.loads(raw) if raw else []
    except ValueError as exc:
        raise RuntimeError("witness overlays must be a JSON list of NAME=VALUE strings") from exc
    if not isinstance(entries, list) or len(entries) > MAX_WITNESSES:
        raise RuntimeError(f"witness overlays must be a list of at most {MAX_WITNESSES} entries")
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
        if name not in WITNESS_NAMES:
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
UNSHARP_SETTINGS = {"amount": "50", "radius": "1.0", "threshold": "0"}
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


def _prepare_private_tiff_root(*, vmon: bool) -> dict[str, object] | None:
    """Own one new, explicitly requested TIFF directory; never expose a host root."""
    raw = os.environ.get(PRIVATE_TIFF_ROOT_ENV, "")
    if not raw:
        return None
    if (vmon or PROFILE != "newworld-native-product-v0228" or
            os.environ.get("NS_E2E_PHOTOSHOP_FILTER") != "1" or
            os.environ.get("NS_E2E_PHOTOSHOP_USE") != "1" or
            os.environ.get("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT") or
            os.environ.get("NS_E2E_PHOTOSHOP_FILTER_INSPECT")):
        raise RuntimeError("private TIFF sharing requires the supported profile and filter-use arm")
    root = Path(raw).expanduser()
    if not root.is_absolute() or root.resolve() != root or root == Path("/"):
        raise RuntimeError("private TIFF root must be absolute and contain no symlink/parent aliases")
    if root.exists() or root.is_symlink():
        raise RuntimeError("private TIFF root must not already exist")
    fixture = FILTER_FIXTURE_HOST
    if (not os.environ.get("NS_E2E_PHOTOSHOP_FIXTURE") or
            fixture != root / PRIVATE_TIFF_NAME or fixture.resolve() != fixture):
        raise RuntimeError("private TIFF fixture must be the unchanged-name direct child of its root")
    # mkdir is exclusive (no exist_ok), and 0700 is applied at creation. A
    # pre-existing directory is not ours, even if it currently looks empty.
    root.mkdir(mode=0o700)
    info = root.stat()
    return {"status": "REQUESTED", "root": str(root), "fixture": str(fixture),
            "root_device": info.st_dev, "root_inode": info.st_ino,
            "root_uid": info.st_uid, "sharing_overlay": "explicit --extfs private directory",
            "post_run_clone": "UNMEASURED: original disposable-clone cleanup is unchanged"}


def _seal_private_tiff(transport: dict[str, object]) -> None:
    root, fixture = Path(transport["root"]), Path(transport["fixture"])
    info, file_info = root.lstat(), fixture.lstat()
    if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or
            (info.st_dev, info.st_ino) != (transport["root_device"], transport["root_inode"]) or
            stat.S_IMODE(info.st_mode) != 0o700 or
            not stat.S_ISREG(file_info.st_mode) or file_info.st_uid != info.st_uid or
            file_info.st_nlink != 1 or
            fixture.resolve().parent != root or
            {item.name for item in root.iterdir()} != {PRIVATE_TIFF_NAME} or
            not 0 < file_info.st_size <= PRIVATE_TIFF_MAX_BYTES):
        raise RuntimeError("private TIFF ownership/containment/size changed before launch")
    transport.update(fixture_sha256=file_sha256(fixture), fixture_bytes=file_info.st_size)


def _private_tiff_engine_args(transport: dict[str, object] | None) -> tuple[str, ...]:
    return ("--extfs", str(transport["root"])) if transport is not None else ()


def _bind_private_tiff_launch(runner: SlotRunner, transport: dict[str, object]) -> None:
    binary, metadata, launch = _validate_provenance(runner)
    expected_args = ["--mousebus", "adb", "--noclipboard", "true",
                     "--extfs", str(transport["root"])]
    if (launch.get("profile") != "newworld-native-product-v0228" or
            launch.get("timeout") != "360" or
            shlex.split(launch.get("args", "")) != expected_args or
            [value for value in launch.get("env", "").split()
             if value.startswith("NS_UI_FOREGROUND_SNAPSHOT=")] !=
            ["NS_UI_FOREGROUND_SNAPSHOT=1"] or
            [value for value in launch.get("env", "").split()
             if value.startswith("NS_UI_DIALOG_TEXT=")] != ["NS_UI_DIALOG_TEXT=1"]):
        raise RuntimeError("private TIFF launch lacks exact supported profile/timeout/engine argv")
    transport.update(status="LAUNCH_BOUND", launch_provenance={
        "binary": str(binary), "experiment": metadata, "launch": launch})


def _witness_private_tiff_unix(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                              transport: dict[str, object]) -> None:
    # Requested prefs are not an observed filesystem. Refuse the known missing
    # input before opening Photoshop, rather than spending its remaining slot.
    marker = "[EXTFS-NEWWORLD] install mounted"
    if transport.get("status") != "LAUNCH_BOUND" or marker not in runner.log_text().splitlines():
        raise RuntimeError("private TIFF launch has no actual ExtFS mount witness")
    witness_dir = artifacts / "private-tiff-unix"
    witness_dir.mkdir()
    _open_finder_path(runner, vnc, witness_dir, ("Unix",), private_unix=True)
    snap = runner.action(lambda: uidump.snapshot(runner.dump_dir, timeout=3.0))
    front = snap.front_window()
    if (not uidump.qualified_finder_owner(snap) or front is None
            or front.title != "Unix" or not front.visible or not front.active):
        raise RuntimeError("private TIFF Unix window was not actually observed")
    (witness_dir / "unix.json").write_text(json.dumps(snap.raw, indent=2) + "\n")
    transport.update(status="UNIX_OBSERVED", mount_witness=marker,
                     unix_window={"snapshot": str(witness_dir / "unix.json"),
                                  "title": front.title, "nonce": snap.raw.get("nonce")})


def _private_tiff_walk(transport: dict[str, object] | None) -> tuple[str, ...]:
    if transport is None:
        return guest_walk(FILTER_FIXTURE_HOST)
    # The same generator/filename/bytes are used. Only the explicitly shared
    # root changes where Unix starts; absolute host components must not leak
    # into this relative guest walk.
    return ("Unix", Path(transport["fixture"]).relative_to(transport["root"]).name)


def _wait_private_photoshop_window(runner: SlotRunner, artifacts: Path, *,
                                   title_contains: str, window_class: str | None,
                                   timeout: float, evidence_stem: str,
                                   baseline_vnc=None, baseline_record=None) -> uidump.Snapshot:
    """Observe this private journey throughout its original absolute deadline."""
    started = time.monotonic()
    deadline = started + timeout
    observations: list[dict[str, object]] = []
    evidence = {"timeout_s": timeout, "title_contains": title_contains,
                "window_class": window_class, "observations": observations, "status": "WAITING"}
    destination = artifacts / f"{evidence_stem}.json"

    def persist():
        temporary = destination.with_suffix(".json.partial")
        temporary.write_text(json.dumps(evidence, indent=2) + "\n")
        temporary.replace(destination)

    try:
        while (remaining := deadline - time.monotonic()) > 0:
            observation: dict[str, object] = {"started_s": time.monotonic() - started}
            observations.append(observation)
            try:
                # Backend A can serialize another idle task's low-memory window
                # list while Photoshop is visible. Require current ownership,
                # and authenticate the exact lease around every guest query.
                def query():
                    # The lease check itself can consume the remainder. Do not
                    # start a new request with the earlier, now-stale budget.
                    query_remaining = deadline - time.monotonic()
                    if query_remaining <= 0:
                        raise ReadinessUnmeasured("private Photoshop observation deadline expired before query")
                    # Deliberately allow this ONE pending request the remaining
                    # original30s/20s phase, replacing the old per-request5s cap.
                    # Guest scheduling/delivery can outlast5s without exhausting
                    # readiness. An unknown completion still stops; only a
                    # completed refusal can license another nonce. This does not
                    # extend the phase or permit a late qualified observation.
                    observation["request_timeout_s"] = query_remaining
                    try:
                        return uidump.snapshot(runner.dump_dir, timeout=observation["request_timeout_s"])
                    except uidump.ForegroundBudgetExpired as exc:
                        # Return completed refusals through action() so its
                        # post-query lease verification still runs. Raising from
                        # the callback would skip that ownership boundary.
                        return exc
                with uidump.foreground_snapshots():
                    result = runner.action(query)
                if isinstance(result, uidump.ForegroundBudgetExpired):
                    raise result
                snap = result
            except uidump.ForegroundBudgetExpired as exc:
                observation.update(status="FOREGROUND_BUDGET", nonce=exc.nonce,
                                   snapshot=exc.receipt)
                # Only this completed, nonce-stamped refusal is retryable. A
                # host timeout may leave a guest request outstanding; replacing
                # it would not establish serial observation or its completion.
            except TimeoutError as exc:
                observation.update(status="HOST_TIMEOUT", error=str(exc))
                raise ReadinessUnmeasured(
                    "private Photoshop window observation timed out with request completion unknown") from exc
            else:
                observation.update(status="QUALIFIED", nonce=snap.raw.get("nonce"), snapshot=snap.raw)
                owner = snap.foreground_process
                if owner is None or not owner.named(PHOTOSHOP.app):
                    raise ReadinessUnmeasured("private Photoshop window has no qualified Photoshop owner")
                screen = snap.raw.get("screen", {})
                width, height = screen.get("width"), screen.get("height")
                matches = snap.find(title_contains=title_contains, window_class=window_class, visible=True)
                # Photoshop palettes can precede its active document in the
                # Window Manager list. List order is not focus authority, but a
                # background or malformed matching window cannot authorize input.
                if len(matches) == 1:
                    window = matches[0]
                    bounds = window.content_bounds
                    dimensions = (width, height, bounds.left, bounds.top, bounds.right, bounds.bottom)
                    valid = (all(type(value) is int for value in dimensions) and
                             0 <= bounds.left < bounds.right <= width and
                             0 <= bounds.top < bounds.bottom <= height)
                    if (window.active and not window.collapsed and not window.suspect and valid
                            and time.monotonic() < deadline):
                        if baseline_vnc is not None:
                            if not isinstance(baseline_record, dict):
                                raise RuntimeError("private baseline observation has no result owner")
                            snap = _observe_private_filter_baseline(
                                runner, baseline_vnc, artifacts, deadline, snap, baseline_record)
                        evidence["status"] = "MATCHED"
                        return snap
            finally:
                observation["finished_s"] = time.monotonic() - started
            persist()
            remaining = deadline - time.monotonic()
            if remaining > 0:
                time.sleep(min(0.25, remaining))
        raise ReadinessUnmeasured(
            f"private Photoshop window observation unavailable within {timeout:g}s: {title_contains}")
    except BaseException as exc:
        evidence.update(status="UNMEASURED" if isinstance(exc, ReadinessUnmeasured) else "INTERRUPTED",
                        error=f"{type(exc).__name__}: {exc}")
        raise
    finally:
        evidence["elapsed_s"] = time.monotonic() - started
        # Missing evidence refuses success, but must not replace a lease or
        # guest failure with an unrelated diagnostic I/O error.
        if sys.exc_info()[0] is None:
            persist()
            if evidence["status"] == "MATCHED" and time.monotonic() >= deadline:
                evidence.update(status="UNMEASURED", error="final evidence write exceeded original window deadline")
                try:
                    persist()
                finally:
                    raise ReadinessUnmeasured("private Photoshop window evidence exceeded original deadline")
        else:
            try:
                persist()
            except Exception:
                pass


class _PrivateFilterObservations:
    """One serial qualified observer, bounded by its caller's existing phase deadline."""

    def __init__(self, runner, artifacts: Path, deadline: float, stem: str):
        self.runner = runner
        self.deadline = deadline
        self.destination = artifacts / (stem + ".json")
        self.record = {"deadline_monotonic": deadline, "status": "OBSERVING", "observations": []}

    def persist(self):
        temporary = self.destination.with_suffix(".json.partial")
        temporary.write_text(json.dumps(self.record, indent=2) + "\n")
        temporary.replace(self.destination)

    def read(self, *, dialog_text=False):
        entry = {"started_monotonic": time.monotonic()}
        self.record["observations"].append(entry)
        try:
            if not self.runner.is_running():
                raise RuntimeError("emulator exited during private Photoshop filter observation")

            def query():
                remaining = self.deadline - time.monotonic()
                if remaining <= 0:
                    raise ReadinessUnmeasured("private Photoshop phase deadline expired before query")
                # A busy synchronous filter may not service UI for several seconds.
                # Give this request the remaining ORIGINAL phase budget. Never
                # replace an uncompleted request after an arbitrary 5-second poll.
                entry["request_timeout_s"] = remaining
                try:
                    return uidump.snapshot(self.runner.dump_dir, timeout=remaining)
                except uidump.ForegroundBudgetExpired as exc:
                    # A completed refusal must return through action(), so its
                    # post-query exact-lease verification cannot be skipped.
                    return exc

            with uidump.foreground_snapshots():
                if dialog_text:
                    with uidump.dialog_text_snapshots():
                        reply = self.runner.action(query)
                else:
                    reply = self.runner.action(query)
            if isinstance(reply, uidump.ForegroundBudgetExpired):
                entry.update(status="FOREGROUND_BUDGET", nonce=reply.nonce, snapshot=reply.receipt)
                return None
            entry.update(status="QUALIFIED", nonce=reply.raw.get("nonce"), snapshot=reply.raw)
            if time.monotonic() >= self.deadline:
                entry["status"] = "LATE_REPLY"
                raise ReadinessUnmeasured("private Photoshop observation arrived after its phase deadline")
            if reply.foreground_process is None or not reply.foreground_process.named(PHOTOSHOP.app):
                raise ReadinessUnmeasured("private Photoshop filter observation has no qualified Photoshop owner")
            return reply
        except TimeoutError as exc:
            entry.update(status="HOST_TIMEOUT", error=str(exc))
            raise ReadinessUnmeasured(
                "private Photoshop filter request completion is unknown; no replacement request issued") from exc
        except BaseException as exc:
            entry.setdefault("status", "INTERRUPTED")
            entry["error"] = f"{type(exc).__name__}: {exc}"
            raise
        finally:
            entry["finished_monotonic"] = time.monotonic()
            if sys.exc_info()[0] is None:
                self.persist()
                if time.monotonic() >= self.deadline:
                    raise ReadinessUnmeasured("private Photoshop observation evidence exceeded its phase deadline")
            else:
                try:
                    self.persist()
                except Exception:
                    pass

    def pause(self, seconds=0.25):
        remaining = self.deadline - time.monotonic()
        if remaining > 0:
            time.sleep(min(seconds, remaining))

    def terminal(self, status):
        self.record["status"] = status
        self.record["finished_monotonic"] = time.monotonic()
        if sys.exc_info()[0] is None:
            self.persist()
            if status in ("COMPLETED", "DISCARDED") and time.monotonic() >= self.deadline:
                self.record.update(status="UNMEASURED", error="final evidence write exceeded original phase deadline")
                try:
                    self.persist()
                finally:
                    raise ReadinessUnmeasured("private Photoshop final evidence exceeded its phase deadline")
        else:
            try:
                self.persist()
            except Exception:
                pass


def _private_window_bounds_valid(snap, window):
    screen = snap.raw.get("screen", {})
    if not isinstance(screen, dict):
        return False
    b = window.content_bounds
    values = (screen.get("width"), screen.get("height"), b.left, b.top, b.right, b.bottom)
    return (all(type(value) is int for value in values)
            and 0 <= b.left < b.right <= values[0]
            and 0 <= b.top < b.bottom <= values[1])


def _private_fixture_windows(snap, *, visible=True):
    allowed = {PRIVATE_TIFF_NAME, PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
    return [w for w in snap.find(visible=visible, window_class="document") if w.title in allowed]


def _private_filter_modal(snap):
    # Empty-titled palettes are ordinary Photoshop windows. Named progress,
    # filter dialogs and every visible alert remain blockers, irrespective of
    # whether they currently deactivate the document beneath them.
    return (snap.raw.get("modalActive") is not False
            or snap.raw.get("frontWindowIsDialogRecord") is not False
            or any(w.is_dialog or w.window_class in ("dialog", "alert")
                   for w in snap.find(visible=True)))


def _wait_private_filter_complete(runner, artifacts: Path, deadline: float):
    observations = _PrivateFilterObservations(runner, artifacts, deadline, "09-filter-completion")
    progress_seen = False
    absent_since = None
    status = "INTERRUPTED"
    try:
        while time.monotonic() < deadline:
            snap = observations.read()
            if snap is None:
                absent_since = None
                observations.pause()
                continue
            progress = bool(snap.find(title="Progress", visible=True))
            unsharp = bool(snap.find(title_contains="Unsharp Mask", visible=True))
            progress_seen = progress_seen or progress
            observations.record["progress_seen"] = progress_seen
            documents = _private_fixture_windows(snap)
            allowed_titles = {PRIVATE_TIFF_NAME, PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
            unknown_named_window = any(w.title and w.title not in allowed_titles
                                       for w in snap.find(visible=True))
            ready = (not progress and not unsharp and not _private_filter_modal(snap)
                     and not unknown_named_window and len(documents) == 1 and documents[0].active
                     and not documents[0].collapsed and not documents[0].suspect
                     and _private_window_bounds_valid(snap, documents[0]))
            if ready:
                now = time.monotonic()
                # A Progress observation must precede this later, qualified
                # completion observation. Without Progress, preserve the old
                # two-second absence envelope, now made of qualified samples.
                if progress_seen or absent_since is not None and now - absent_since >= 2.0:
                    status = "COMPLETED"
                    return snap
                if absent_since is None:
                    absent_since = now
            else:
                absent_since = None
            observations.pause()
        status = "UNMEASURED"
        raise ReadinessUnmeasured("private Unsharp completion unavailable within original filter deadline")
    except BaseException as exc:
        status = "UNMEASURED" if isinstance(exc, ReadinessUnmeasured) else "INTERRUPTED"
        observations.record["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        observations.terminal(status)


def _private_save_question_filename(text):
    # These complete English forms have one quoted document operand. Word
    # boundaries alone would wrongly accept "Other NewSheep Filter Bench.tif"
    # or a question naming several files. Unknown variants remain unsupported.
    # Preserve the operand bytes: collapsing whitespace inside quotes would
    # alias a different filename to the generated fixture.
    text = text.strip()
    patterns = (
        r'Save changes to (?:the Adobe Photoshop document )?"([^"\r\n]+)" before closing\?',
        r'Save changes to (?:the Adobe Photoshop document )?“([^“”\r\n]+)” before closing\?',
    )
    for pattern in patterns:
        match = re.fullmatch(pattern, text)
        if match is not None:
            return match.group(1)
    return None


def _private_discard_button(snap, dialog):
    if (snap.foreground_process is None or not snap.foreground_process.named(PHOTOSHOP.app) or
            dialog is None or dialog is not snap.front_dialog() or
            not dialog.active or not dialog.visible or dialog.collapsed or
            dialog.suspect or not _private_window_bounds_valid(snap, dialog)):
        return None
    # Only a live, resolved save question naming this exact fixture authorizes
    # its discard control. A generic No button in another prompt is unrelated.
    texts = uidump.qualified_dialog_text(snap, dialog)
    if len(texts) == 1:
        text = texts[0]
    elif len(texts) == 2:
        # Actual Photoshop uses two disabled static items6/7. Join only the
        # measured complete prefix/operand layout, inserting ONE separator
        # outside the quoted filename. Never trim/collapse operand whitespace.
        first, second = snap.raw["dialogText"]["items"]
        a, b = first["rectLocal"], second["rectLocal"]
        if (texts[0] != "Save changes to the Adobe Photoshop document" or
                second["index"] != first["index"] + 1 or a[1] != b[1] or
                a[2] != b[0] or a[2]-a[0] != 16 or b[2]-b[0] != 16 or
                not re.fullmatch(r'(?:"[^"\r\n]+"|“[^“”\r\n]+”) before closing\?', texts[1])):
            return None
        text = texts[0] + " " + texts[1]
    else:
        return None
    if _private_save_question_filename(text) != PRIVATE_TIFF_NAME:
        return None
    b = dialog.content_bounds
    buttons = [item for item in dialog.items
               if item.type == "button" and item.actionable is True and item.enabled
               and item.hidden is False and item.on_screen is True and not item.dimmed
               and item.live_state == "live" and item.rect_source == "ControlRecord"
               and b.left <= item.rect.left < item.rect.right <= b.right
               and b.top <= item.rect.top < item.rect.bottom <= b.bottom]
    labels = {item.text for item in buttons}
    if "Cancel" not in labels or not labels.intersection({"Save", "Yes"}):
        return None
    discard = [item for item in buttons if item.text in ("Don't Save", "Don’t Save", "No")]
    return discard[0] if len(discard) == 1 else None


def _private_discard_gesture(vnc, center, deadline, evidence):
    """One bounded gesture; transport uncertainty always stops this workflow."""
    import math
    client = getattr(vnc, "_client", None)
    original_timeout = getattr(client, "timeout", None)
    if (type(original_timeout) not in (int, float) or not math.isfinite(original_timeout)
            or original_timeout <= 0):
        raise ReadinessUnmeasured("private discard transport has no bounded per-RPC timeout")
    point = vnc.canvas_point(*center)
    record = {"scope": "host RPC observations, not serialized guest input proof", "rpcs": [],
              "press_issued": False, "release_confirmed": False, "release_uncertain": False}
    evidence["gesture"] = record
    pending = False
    release_confirmed = False

    def remaining(reserve=0.0):
        value = deadline - time.monotonic() - reserve
        if value <= 0:
            raise ReadinessUnmeasured("private discard gesture exhausted its original close deadline")
        return value

    def rpc(name, *args):
        nonlocal pending
        entry = {"method": name, "started_monotonic": time.monotonic(), "status": "STARTED"}
        record["rpcs"].append(entry)
        timeout = min(original_timeout, remaining())
        entry["timeout_s"] = timeout
        client.timeout = timeout
        try:
            result = getattr(client, name)(*args)
            entry["status"] = "RETURNED"
            # Even a returned transport operation cannot authorize later input
            # or workflow acceptance after the absolute phase deadline.
            remaining()
            return result
        except TimeoutError as exc:
            pending = True
            entry.update(status="COMPLETION_UNKNOWN", error=str(exc))
            raise
        finally:
            client.timeout = original_timeout
            entry["finished_monotonic"] = time.monotonic()

    try:
        remaining(3.35)
        rpc("mouseMove", *point)
        # Move latency is real phase time. Recheck before the old 3s settle,
        # then again before Down; never turn a delayed move into a late press.
        remaining(3.35)
        time.sleep(3.0)
        remaining(0.35)
        record["press_issued"] = True  # A timeout can follow actual delivery.
        rpc("mouseDown", 1)
        remaining(0.35)
        record["hold_started_monotonic"] = time.monotonic()
        time.sleep(0.35)
        record["hold_finished_monotonic"] = time.monotonic()
        rpc("mouseUp", 1)
        release_confirmed = True
        record["release_confirmed"] = True
    except BaseException as primary:
        record["error"] = f"{type(primary).__name__}: {primary}"
        # Release only if Down was actually issued. After a timeout the proxy's
        # uncorrelated response queue may contain a late earlier result: a
        # cleanup return therefore NEVER proves release or rescues acceptance.
        if record["press_issued"] and not release_confirmed:
            record["release_uncertain"] = True
            if deadline - time.monotonic() > 0:
                try:
                    rpc("mouseUp", 1)
                    record["cleanup_release"] = "REQUEST_RETURNED; uncertain after primary failure"
                except BaseException as cleanup:
                    record["cleanup_release"] = f"UNMEASURED: {type(cleanup).__name__}: {cleanup}"
            else:
                record["cleanup_release"] = "NOT_ISSUED: original deadline exhausted"
        if isinstance(primary, TimeoutError):
            raise ReadinessUnmeasured("private discard pointer RPC completion unknown; workflow stopped") from primary
        raise
    finally:
        client.timeout = original_timeout
        record["pending_rpc"] = pending
        record["finished_monotonic"] = time.monotonic()


def _retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations):
    receipt = {"status": "NOT_ATTEMPTED", "reason": "phase budget exhausted"}
    observations.record["prompt_capture"] = receipt
    client = getattr(vnc, "_client", None)
    if client is None or not hasattr(client, "timeout") or time.monotonic() >= deadline:
        return
    import math
    previous = client.timeout
    if (type(previous) not in (int, float) or not math.isfinite(previous) or previous <= 0):
        receipt.update(status="CAPTURE_UNAVAILABLE", reason="existing VNC timeout is not a finite positive bound")
        return
    destination = artifacts / "10-filter-discard-refused.png"
    try:
        def capture():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            client.timeout = min(previous, remaining)
            vnc.capture(str(destination))
            receipt.update(status="RETAINED" if time.monotonic() < deadline else "LATE",
                           frame=destination.name)
        runner.action(capture)
    except LifecycleLeaseError:
        raise
    except Exception as exc:
        receipt.update(status="CAPTURE_UNAVAILABLE", error=f"{type(exc).__name__}: {exc}")
    finally:
        client.timeout = previous


def _discard_private_filter_document(runner, vnc, artifacts: Path, deadline: float):
    observations = _PrivateFilterObservations(runner, artifacts, deadline, "10-filter-discard")
    clicked = False
    status = "INTERRUPTED"
    try:
        while time.monotonic() < deadline:
            snap = observations.read(dialog_text=True)
            if snap is None:
                observations.pause()
                continue
            dialog = snap.front_dialog()
            if dialog is not None:
                try:
                    discard = _private_discard_button(snap, dialog)
                    if discard is None:
                        raise ReadinessUnmeasured("private Photoshop close prompt is not an authenticated fixture save question")
                except CensusUnmeasured as exc:
                    # This is a completed optional text observation, not a Quit
                    # process-census endpoint. Preserve the cause without falsely
                    # classifying a missing prompt capability as census failure.
                    _retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations)
                    raise ReadinessUnmeasured("private Photoshop save-prompt text unavailable: " + str(exc)) from exc
                except ReadinessUnmeasured:
                    # The UI request completed. Retain pixels only if a separate
                    # bounded capture returns; pixels cannot rescue text authority.
                    _retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations)
                    raise
                if not clicked:
                    observations.record["discard_action"] = {
                        "nonce": snap.raw.get("nonce"), "text": discard.text,
                        "center": list(discard.rect.center), "scope": "qualified save prompt; lease-guarded click"}
                    observations.persist()
                    runner.action(lambda: _private_discard_gesture(
                        vnc, discard.rect.center, deadline, observations.record["discard_action"]))
                    clicked = True
                    observations.pause(2.0)
                else:
                    observations.pause()
                continue
            if _private_filter_modal(snap):
                raise ReadinessUnmeasured("private Photoshop close exposed an unknown blocking custom dialog")
            named_documents = [w for w in snap.find(visible=True, window_class="document")
                               if w.title and w.title not in ("File Browser",)]
            if not _private_fixture_windows(snap, visible=None) and not named_documents:
                # A click is not a close witness. Only a later fresh qualified
                # Photoshop snapshot with no fixture or blocking modal is one.
                status = "DISCARDED"
                return snap
            observations.pause()
        status = "UNMEASURED"
        raise ReadinessUnmeasured("private Photoshop fixture absence unavailable within original close deadline")
    except BaseException as exc:
        status = "UNMEASURED" if isinstance(exc, ReadinessUnmeasured) else "INTERRUPTED"
        observations.record["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        observations.record["discard_click_issued"] = clicked
        observations.terminal(status)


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
    after = _decoded_tiff_rgb(path)
    transport.update(decoded_rgb_after=after, decoded_rgb_unchanged=(after == before),
                     post_shutdown_fixture_sha256=file_sha256(path))
    # Photoshop may legitimately rewrite container metadata; only decoded pixel
    # identity establishes that closing with discard did not persist the filter.
    if after != before:
        raise RuntimeError("private Photoshop discard persisted changed decoded TIFF pixels")


def _observe_private_filter_baseline(runner, vnc, artifacts, deadline, initial, record):
    """One retained pair plus fresh input authority inside the ORIGINAL30s."""
    began = time.monotonic()
    if deadline <= began:
        raise ReadinessUnmeasured("private baseline has no original document budget remaining")
    record.update(status="UNMEASURED", tracker="#3081", reason="independent faithful render/pixel oracle unavailable",
                  scope="one qualified pre-context/frame pair; fresh post-context authorizes input, not pixels",
                  deadline_monotonic=deadline, max_pairs=1, previous_pair_cap=16, samples=[],
                  input_authority="PENDING")
    observations = _PrivateFilterObservations(runner, artifacts, deadline, "06-baseline-context")
    evidence_path = artifacts / "06-baseline-render-evidence.json"

    def require_time(cause):
        if time.monotonic() >= deadline:
            raise ReadinessUnmeasured(cause)

    def qualified_context(snap):
        owner = snap.foreground_process
        if owner is None or not owner.named(PHOTOSHOP.app):
            raise ReadinessUnmeasured("private baseline lacks current qualified Photoshop owner")
        # Recheck the same raw receipt, including clean AF0. Geometry and an
        # attached owner object alone are not fresh foreground authority.
        nonce = snap.raw.get("nonce")
        if not isinstance(nonce, str) or re.fullmatch(r"[A-Za-z0-9_-]{1,64}", nonce) is None:
            raise ReadinessUnmeasured("private baseline foreground nonce unavailable")
        raw_owner = uidump.validate_foreground(snap.raw, nonce)
        if raw_owner.psn != owner.psn or not raw_owner.named(PHOTOSHOP.app):
            raise ReadinessUnmeasured("private baseline foreground receipt disagrees with owner")
        documents = _private_fixture_windows(snap)
        if (len(documents) != 1 or documents[0].title != PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"
                or not documents[0].active or documents[0].collapsed or documents[0].suspect
                or not _private_window_bounds_valid(snap, documents[0])
                or _private_filter_modal(snap) or snap.find(title="Progress", visible=True)
                or snap.find(title_contains="Unsharp Mask", visible=True)):
            raise ReadinessUnmeasured("private baseline lacks exact active fixture context before menu input")
        document = documents[0]
        pointer = document._d.get("ptr")
        screen = snap.raw.get("screen", {})
        if (not isinstance(pointer, str) or re.fullmatch(r"0x[0-9a-f]{8}", pointer) is None
                or not int(pointer, 16) or int(pointer, 16) % 2
                or type(screen.get("depth")) is not int or screen["depth"] not in (1, 2, 4, 8, 16, 32)):
            raise ReadinessUnmeasured("private baseline window identity/screen depth unavailable")
        bounds = document.content_bounds
        return (owner.psn, pointer, document.title,
                (bounds.left, bounds.top, bounds.right, bounds.bottom), dict(screen))

    def persist():
        evidence_path.write_text(json.dumps(record, indent=2) + "\n")

    try:
        identity = qualified_context(initial)
        frame = artifacts / "06-baseline-00.png"
        context = artifacts / "06-baseline-00.json"
        sample = {"frame": frame.name, "context": context.name, "nonce": initial.raw.get("nonce"),
                  "context_scope": "qualified snapshot precedes capture; no joined-frame authority",
                  "viewport": dict(initial.find(title=identity[2], visible=True)[0]._d["contentBounds"]),
                  "zoom": "6.25%", "diagnostic_region": [69, 78, 340, 349],
                  "region_authority": "legacy pinned ROI; rendering fidelity unqualified",
                  "pixel_status": "UNMEASURED", "started_monotonic": time.monotonic()}
        record["samples"].append(sample)

        def capture():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise ReadinessUnmeasured("private baseline deadline expired before framebuffer request")
            client = vnc._client
            old_timeout = client.timeout
            if (type(old_timeout) not in (int, float) or not math.isfinite(old_timeout)
                    or old_timeout <= 0):
                raise ReadinessUnmeasured("private baseline transport has no bounded RPC timeout")
            client.timeout = min(old_timeout, remaining)
            sample["capture_timeout_s"] = client.timeout
            try:
                vnc.capture(str(frame))
            except TimeoutError as exc:
                raise ReadinessUnmeasured("private baseline framebuffer request completion unknown") from exc
            finally:
                client.timeout = old_timeout
        runner.action(capture)
        require_time("private baseline capture exceeded original document deadline")
        with Image.open(frame) as image:
            image.load()
            if image.size != (identity[4]["width"], identity[4]["height"]):
                raise ReadinessUnmeasured("private baseline framebuffer/context geometry disagrees")
            sample["frame_dimensions"] = list(image.size)
        context.write_text(json.dumps(initial.raw, indent=2) + "\n")
        sample["finished_monotonic"] = time.monotonic()
        record.update(last_frame=frame.name, last_context=context.name)
        # Sixteen was an observation cap, never a requirement to consume the
        # remaining readiness budget. Retain this one pre-context/frame pair;
        # canonical06 must not silently become an unpaired post-capture read.
        shutil.copyfile(frame, artifacts / "06-filter-source.png")
        shutil.copyfile(context, artifacts / "06-filter-source.json")
        (artifacts / "06-filter-source.txt").write_text(initial.render() + "\n")
        require_time("private baseline pair persistence exceeded original document deadline")

        # The frame/pre-context pair is diagnostic only. Input needs a NEW
        # qualified observation after capture, within this same absolute budget.
        # A newer refusal/unknown reply cannot fall back to the earlier context.
        post = observations.read()
        if post is None:
            raise ReadinessUnmeasured("private baseline post-capture foreground refused; no pre-context fallback")
        require_time("private baseline post-capture reply exceeded original document deadline")
        if post.raw.get("nonce") == initial.raw.get("nonce") or qualified_context(post) != identity:
            raise ReadinessUnmeasured("private baseline post-capture authority changed context or reused nonce")
        authority = artifacts / "06-baseline-post-authority.json"
        authority.write_text(json.dumps(post.raw, indent=2) + "\n")
        record.update(post_authority=authority.name, post_nonce=post.raw.get("nonce"),
                      post_scope="fresh post-capture input authority; not frame/pixel qualification",
                      input_authority="QUALIFIED")
        return post
    except BaseException as exc:
        record.update(input_authority="REFUSED" if isinstance(exc, ReadinessUnmeasured) else "INTERRUPTED",
                      error=f"{type(exc).__name__}: {exc}")
        raise
    finally:
        record["finished_monotonic"] = time.monotonic()
        if sys.exc_info()[0] is None:
            persist()
            if time.monotonic() >= deadline:
                record.update(input_authority="REFUSED", error="baseline final persistence exceeded original deadline")
                try:
                    persist()
                finally:
                    raise ReadinessUnmeasured("private baseline evidence exceeded original document deadline")
        else:
            try:
                persist()
            except Exception:
                pass


def _private_filter_pixel_evidence(before_path, after_path):
    # The known missing independent oracle is a capability limitation (#3081),
    # not a reason to skip the workflow or call arbitrary changed pixels a PASS.
    # Required capture/read errors still propagate; only pixel qualification is
    # deferred, irrespective of whether these diagnostic numbers are high/low.
    with Image.open(before_path) as before_image, Image.open(after_path) as after_image:
        if before_image.size != (640, 480) or after_image.size != (640, 480):
            raise ReadinessUnmeasured("private filter pixel captures disagree with supported viewport geometry")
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
    if workload.get("settings") != dict(UNSHARP_SETTINGS):
        raise RuntimeError("private filter mode lacks strict benchmark settings")
    if result.get("clean_shutdown") is not True:
        raise RuntimeError("private filter mode did not authenticate clean shutdown")
    if (transport.get("decoded_rgb_unchanged") is not True
            or not isinstance(transport.get("decoded_rgb_before"), dict)
            or transport.get("decoded_rgb_before") != transport.get("decoded_rgb_after")):
        raise RuntimeError("private filter mode did not prove decoded TIFF nonpersistence")
    raise FilterEvidenceUnmeasured(
        "private Photoshop functional endpoints completed; independent render/pixel fidelity remains UNMEASURED (#3081)")


def _witness_private_tiff_document(transport: dict[str, object], snap: uidump.Snapshot,
                                  artifacts: Path) -> None:
    # Photoshop's palettes can be first in the Window Manager list while its
    # real TIFF document remains active (retained 06-filter-source, index 13).
    # Require the unique named active document, not a palette's empty title.
    # Accept the exact basename or the exact decoration observed on this
    # 4096x4096 RGB fixture (06-filter-source). Prefix matching would also
    # authorize a different file such as ".tif.backup"; unknown zoom/mode or
    # appended title text needs its own evidence, not a broader parser.
    allowed_titles = {PRIVATE_TIFF_NAME, PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
    documents = [window for window in snap.find(
        visible=True, window_class="document") if window.title in allowed_titles]
    if (transport.get("status") != "UNIX_OBSERVED" or len(documents) != 1 or
            not documents[0].active or documents[0].collapsed):
        raise RuntimeError("private TIFF document open lacks actual Unix/document witnesses")
    document = documents[0]
    path = artifacts / "private-tiff-document.json"
    path.write_text(json.dumps(snap.raw, indent=2) + "\n")
    transport.update(status="DOCUMENT_OBSERVED", document_window={
        "snapshot": str(path), "title": document.title, "nonce": snap.raw.get("nonce")})


def _filter_profile_requested() -> bool:
    return (os.environ.get("NS_E2E_PHOTOSHOP_FILTER_PROFILE") == "1"
            or os.environ.get(FILTER_BRIDGE_CENSUS_ENV) == "1")


def _artifact_path() -> Path:
    requested = os.environ.get("NS_E2E_PHOTOSHOP_ARTIFACT_DIR", "")
    path = Path(requested).resolve() if requested else (
        HERE / "artifacts" / f"newworld-photoshop701-{time.strftime('%Y%m%d-%H%M%S')}")
    root = (HERE / "artifacts").resolve()
    if path == root or root not in path.parents:
        raise RuntimeError(f"Photoshop artifact path escaped {root}: {path}")
    return path


def _artifact_dir() -> Path:
    path = _artifact_path()
    # Under the native NVRAM creator (#3422 A) the parent already made this directory for
    # the device bundle alone; any other pre-existing content is still refused.
    wrapped_fresh = (native_nvram.wrapped() and path.is_dir()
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
        "frames_per_attempt": UNSHARP_SAMPLE_FRAMES,
        "sample_delays_seconds": list(UNSHARP_SAMPLE_DELAYS),
        "max_attempts": UNSHARP_ATTEMPTS,
        "matched": matched,
        "samples": samples,
        **({"diagnostics": diagnostics} if diagnostics is not None else {}),
    }, indent=2) + "\n")
    temporary.replace(destination)


def _configure_unsharp_settings(vnc: Vnc, snapshot: uidump.Snapshot,
                                artifacts: Path, *, runner: SlotRunner | None = None) -> dict[str, str]:
    """Set explicit filter inputs before the scored boundary and OCR-check them."""
    expected = dict(UNSHARP_SETTINGS)
    samples: list[dict[str, object]] = []
    matched = None
    started = time.monotonic()
    diagnostics: dict[str, object] = {
        "status": "IN_PROGRESS", "started_monotonic": started,
        "operations": [], "guest_screen": snapshot.raw.get("screen", "UNMEASURED"),
        "target_mapping_scope": "pre-action projection, not serialized pointer-event evidence",
        "lease": "UNMEASURED", "configured_slot_timeout_s": getattr(runner, "timeout", "UNMEASURED"),
        # The lease's start predates the wrapper watchdog. It is an ownership
        # token, not its timer origin; adding 360 would invent a deadline.
        "slot_deadline": "UNMEASURED: watchdog timer origin is not published",
        "remaining_slot_s": "UNMEASURED",
    }
    if runner is not None:
        try:
            runner.guard.verify()
            diagnostics["lease"] = {"status": "AUTHENTICATED_AT_SETTINGS_ENTRY",
                                    "identity": runner.guard.identity.to_dict()}
        except Exception as exc:
            diagnostics["lease"] = f"UNMEASURED: {type(exc).__name__}: {exc}"

    def geometry():
        # Attribute reads only: no framebuffer RPC, geometry update or input.
        try:
            protocol = getattr(getattr(vnc, "_client", None), "protocol", None)
            return {"declared_guest": getattr(vnc, "_guest_geometry", None),
                    "protocol_dimensions": [getattr(protocol, "width", None),
                                            getattr(protocol, "height", None)]}
        except Exception as exc:
            return {"status": f"UNMEASURED: {type(exc).__name__}: {exc}"}

    def mapped_targets(*points):
        try:
            mapping = getattr(vnc, "canvas_point", None)
            return [list(mapping(*point)) for point in points] if mapping else "UNMEASURED"
        except Exception as exc:
            return f"UNMEASURED: {type(exc).__name__}: {exc}"

    def persist_partial():
        diagnostics["elapsed_s"] = time.monotonic() - started
        try:
            _write_unsharp_sampling_evidence(
                artifacts, expected, samples, matched=matched, diagnostics=diagnostics)
        except Exception as exc:
            # Added diagnostic I/O must not replace the original input/RPC/OCR
            # exception or change its terminal verdict. Existing final writes
            # below retain their original error behavior.
            diagnostics["partial_write_error"] = f"{type(exc).__name__}: {exc}"

    def observe(phase, action, **details):
        operation = {"phase": phase, "started_monotonic": time.monotonic(),
                     "status": "IN_PROGRESS", "geometry": geometry(), **details}
        # Finite existing loops bound this list: three fields, three attempts,
        # eight samples each. It neither adds a retry nor extends the slot.
        diagnostics["operations"].append(operation)
        persist_partial()  # Retain the active operation before a blocking RPC.
        action_started = time.monotonic()
        try:
            value = action()
            operation["status"] = "COMPLETE"
            return value
        except BaseException as exc:
            operation["status"] = "INTERRUPTED"
            operation["error"] = f"{type(exc).__name__}: {exc}"
            raise
        finally:
            ended = time.monotonic()
            operation["elapsed_s"] = ended - operation["started_monotonic"]
            operation["action_elapsed_s"] = ended - action_started
            persist_partial()

    try:
        windows = snapshot.find(title="Unsharp Mask", visible=True)
        if len(windows) != 1 or not windows[0].active:
            raise RuntimeError("Unsharp Mask settings window was not uniquely active")
        bounds = windows[0].content_bounds
        diagnostics["dialog_content_bounds"] = {
            name: getattr(bounds, name) for name in ("left", "top", "right", "bottom")}
        screen = snapshot.raw.get("screen", {})
        if not isinstance(screen, dict):
            raise ocr.OcrUnmeasured("Unsharp Mask requires known guest geometry")
        dimensions = (screen.get("width"), screen.get("height"))
        crop_box = (bounds.left, bounds.top, bounds.right, bounds.bottom)
        if (not all(type(value) is int and value > 0 for value in dimensions)
                or not all(type(value) is int for value in crop_box)
                or not (0 <= bounds.left < bounds.right <= dimensions[0]
                        and 0 <= bounds.top < bounds.bottom <= dimensions[1])):
            raise ocr.OcrUnmeasured("Unsharp Mask requires an in-frame dialog and known guest geometry")
        # The field offsets and neutral parking margin were qualified only for
        # this measured content size. In-bounds alone is insufficient: a smaller
        # dialog can put its lower-right margin directly on Threshold's value.
        # Translation is allowed; another layout needs its own qualification.
        if (bounds.right - bounds.left, bounds.bottom - bounds.top) != (322, 393):
            raise ocr.OcrUnmeasured("Unsharp Mask requires the qualified 322x393 dialog layout")
        declared = getattr(vnc, "_guest_geometry", None)
        known_geometry = geometry()
        protocol_dimensions = known_geometry.get("protocol_dimensions")
        if (protocol_dimensions != list(dimensions)
                or declared is not None and declared != dimensions):
            raise ocr.OcrUnmeasured("Unsharp Mask requires matching unscaled guest and VNC geometry")
        parking_target = (bounds.right - 8, bounds.bottom - 8)
        if (not (bounds.left <= parking_target[0] < bounds.right
                 and bounds.top <= parking_target[1] < bounds.bottom)
                or mapped_targets(parking_target) != [list(parking_target)]):
            raise ocr.OcrUnmeasured("Unsharp Mask pointer parking requires an unscaled in-dialog target")
        diagnostics["dialog_crop_bounds"] = list(crop_box)
        # Coordinates are relative to the observed dialog content bounds, not the
        # screen. Photoshop's custom controls are absent from classic UIDUMP.
        fields = (
            ("amount", 264, UNSHARP_SETTINGS["amount"]),
            ("radius", 309, UNSHARP_SETTINGS["radius"]),
            ("threshold", 355, UNSHARP_SETTINGS["threshold"]),
        )
        # Authenticate every field before sending any input, not after an
        # earlier edit has already changed the dialog.
        if not all(bounds.left <= x < bounds.right and bounds.top <= y < bounds.bottom
                   for _name, dy, _value in fields
                   for x, y in ((bounds.left + 116, bounds.top + dy),
                                (bounds.left + 84, bounds.top + dy))):
            raise ocr.OcrUnmeasured("Unsharp Mask settings fields were outside the observed dialog")
        def replace_field(dy: int, value: str) -> None:
            selection_start = (bounds.left + 116, bounds.top + dy)
            selection_end = (bounds.left + 84, bounds.top + dy)
            if not all(bounds.left <= point[0] < bounds.right
                       and bounds.top <= point[1] < bounds.bottom
                       for point in (selection_start, selection_end)):
                raise RuntimeError("Unsharp Mask settings geometry was out of bounds")
            # These are Photoshop-owned custom controls. Use the full NewWorld
            # convergence/sample cadence and select the complete text by dragging
            # right-to-left. Command-A is not reliable in these controls, while a
            # point click can leave a final persisted digit after the caret.
            observe("input-drag", lambda: vnc.held_drag(*selection_start, *selection_end),
                    field=next(name for name, offset, _value in fields if offset == dy),
                    guest_targets=[list(selection_start), list(selection_end)],
                    mapped_targets=mapped_targets(selection_start, selection_end))
            observe("input-type", lambda: vnc.type_text(value, delay=0.08), value=value)

        for _name, dy, value in fields:
            replace_field(dy, value)
        configured = artifacts / "08-unsharp-configured.png"
        # The field that holds focus carries the text caret, and the caret is drawn
        # merged into a single-digit glyph often enough that OCR reads the field as
        # blank (#779: six byte-identical blank Threshold reads while the retained
        # frames all showed a 0). One frame therefore cannot distinguish a dropped
        # keystroke from an obscured value, so sample several frames with no input
        # in between and let the caret blink out on its own. Retyping between
        # observations is what previously resynchronised the sampler to the phase
        # that fails; recovery input now happens only after a whole window of
        # frames agreed the field was unreadable.
        for attempt in range(1, UNSHARP_ATTEMPTS + 1):
            diagnostics["attempt"] = attempt
            # The selection drag leaves the rendered pointer over Threshold's first
            # glyph. Actual over/away controls show that obstruction hiding the
            # zero. Move only the pointer to this dialog's observed blank margin
            # once after edits; keep the entire sampling window free of input.
            # Preserve the measured 3s convergence allowance from that control;
            # the transport's generic 0.2s default was not qualified here.
            observe("pointer-park", lambda: vnc.move(*parking_target, settle=3.0),
                    guest_targets=[list(parking_target)],
                    mapped_targets=mapped_targets(parking_target),
                    settle_s=3.0,
                    intervention="pointer motion only; no button, key or retype")
            window: list[dict[str, str]] = []
            for sample, delay in enumerate(UNSHARP_SAMPLE_DELAYS, start=1):
                diagnostics["sample"] = sample
                observe("sample-delay", lambda: time.sleep(delay), delay_s=delay)
                stem = f"08-unsharp-configured-attempt-{attempt}-sample-{sample}"
                frame = artifacts / f"{stem}.png"
                observe("capture", lambda: vnc.capture(str(frame)), frame=frame.name)
                crop = artifacts / f"{stem}-dialog.png"

                def crop_dialog():
                    try:
                        with Image.open(frame) as captured:
                            diagnostics["last_frame_dimensions"] = list(captured.size)
                            if captured.size != dimensions:
                                raise ocr.OcrUnmeasured(
                                    "Unsharp Mask captured frame disagreed with authenticated guest geometry")
                            # Full-frame PSM11 drops Amount's value on the
                            # measured 640x480 layout. An unresized, lossless
                            # whole-dialog crop preserves all three fields from
                            # this one frame; it never combines OCR readings.
                            captured.crop(crop_box).save(crop)
                    except OSError as exc:
                        raise ocr.OcrUnmeasured("Unsharp Mask captured frame could not be read") from exc

                observe("dialog-crop", crop_dialog, frame=frame.name, crop=crop.name,
                        crop_bounds=list(crop_box))
                text = observe("ocr", lambda: ocr.read(crop, psm=11), frame=frame.name,
                               crop=crop.name, crop_bounds=list(crop_box))
                (artifacts / f"{stem}.ocr.txt").write_text(text)
                observed = _parse_unsharp_settings(text)
                window.append(observed)
                samples.append({"attempt": attempt, "sample": sample,
                                "frame": frame.name, "crop": crop.name,
                                "crop_bounds": list(crop_box), "observed": observed})
                persist_partial()
                if observed == expected:
                    shutil.copyfile(frame, configured)
                    (artifacts / "08-unsharp-configured.ocr.txt").write_text(text)
                    _write_unsharp_sampling_evidence(artifacts, expected, samples,
                                                     matched=samples[-1], diagnostics=diagnostics)
                    matched = samples[-1]
                    diagnostics["status"] = "MATCHED"
                    return dict(UNSHARP_SETTINGS)
            if attempt == UNSHARP_ATTEMPTS:
                # Do not send recovery input we will never observe: the guard is
                # about to fail, and a trailing keystroke would land next to the
                # scored boundary for no diagnostic value.
                break
            # Nothing in the window matched. OCR cannot distinguish a mistyped
            # value from a misread one; its readings only choose the existing
            # bounded recovery targets, never establish a guest-state failure.
            # If all fields only read blank/expected, re-enter the focused field.
            wrong = [(name, dy, value) for name, dy, value in fields
                     if any(observed[name] not in ("", value) for observed in window)]
            for _name, dy, value in (wrong or [fields[-1]]):
                replace_field(dy, value)
        _write_unsharp_sampling_evidence(artifacts, expected, samples, matched=None,
                                         diagnostics=diagnostics)
        # The only witness here is OCR of Photoshop's custom controls, which classic UIDUMP cannot
        # read. OCR may confirm the typed values (the PASS path above still requires that match),
        # but a reading that never matches cannot tell a mistyped field from a misread one, so it
        # is unmeasured, not a guest FAIL (sse2e/ocr.py). The run still never passes.
        raise ocr.OcrUnmeasured(
            f"Unsharp Mask settings did not normalize: expected={expected} "
            f"samples={[entry['observed'] for entry in samples]}")
    except BaseException as exc:
        diagnostics["status"] = "INTERRUPTED"
        diagnostics["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        persist_partial()  # Also keep partials when settings never finish.


def _finder_front_is(runner: SlotRunner, title: str,
                     snap: uidump.Snapshot | None = None) -> bool:
    """Reconcile UIDUMP with the independent front-application stream.

    Detailed JIT profiling can delay UIDUMP long enough for an otherwise
    successful Finder open to look stale. Sending another shortcut in that
    state queues input behind the profiler and can close the correct window
    later. The periodic APP record is produced independently and names the
    same guest-owned front window, so accept either current observable while
    requiring the newest APP event to match exactly.
    """
    if snap is not None:
        front = snap.front_window()
        if front is not None and front.title == title:
            return True
    for line in reversed(runner.log_text().splitlines()):
        event = observe.parse_app(line)
        if event is None:
            continue
        return event.app == "Finder" and not event.modal and event.title == title
    return False


def _non_modal_guard_pipeline() -> guards.GuardPipeline:
    """Keep DSErr / DiskRepair / SoftwareUpdate guards active while driving Photoshop modals."""
    return guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )


def _make_driver(
    runner: Any,
    vnc: Any,
    artifacts: Path | None = None,
    *,
    guard_pipeline: guards.GuardPipeline | None = None,
) -> UiDriver:
    """Construct a Layer-3 UiDriver bound to ``runner``, ``vnc``, and ``dump_dir``."""
    dump_dir = getattr(runner, "dump_dir", None)
    transport = session.FilePollSnapshotTransport(dump_dir) if dump_dir is not None else None
    return UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=transport,
        dump_dir=dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guard_pipeline or _non_modal_guard_pipeline(),
        clock=time.monotonic,
        sleep=time.sleep,
        capture_bundle_on_failure=artifacts is not None,
    )


def _wait_for_finder_front(runner: SlotRunner, title: str, timeout: float,
                           refusals: list[str] | None = None) -> bool:
    deadline = time.monotonic() + timeout

    def read(*, timeout):
        runner.verify()
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Finder front deadline expired before read")
        try:
            snap = uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except uidump.SnapshotUnavailable as exc:
            runner.verify()
            # Outer attempts may later exhaust on silence alone. Keep the
            # first refused observation for this component's public failure.
            if refusals is not None and not refusals:
                refusals.append(str(exc))
            raise
        except TimeoutError:
            # An ordinary silent read still has an independent APP witness.
            # Re-raise an unmatched silence so the wait retains its reason.
            matched = _finder_front_is(runner, title)
            runner.verify()
            if not matched:
                raise
            return True
        matched = _finder_front_is(runner, title, snap)
        runner.verify()
        return matched

    return waits.wait_for_snapshot(
        read, bool, step=f"finder_front:{title}",
        timeout=max(0.0, deadline - time.monotonic()), poll=0.2,
        snapshot_timeout=2.0, capture_bundle_on_failure=False,
        clock=time.monotonic, sleep=time.sleep,
    )


def _finder_opened(events: list[observe.AppEvent], snap: uidump.Snapshot,
                   title: str) -> observe.AppEvent | None:
    """Recognize a completed Open from its post-command APP suffix and fresh dump."""
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (not snap.nonce or type(ticks) is not int or front is None
            or snap.raw.get("modalActive") is not False
            or snap.front_window_is_dialog_record is not False or front.is_dialog):
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x0*[1-9a-fA-F][0-9a-fA-F]*", ptr):
        return None
    split = next((index for index, event in enumerate(events) if event.ticks > ticks), len(events))
    if not split:
        return None
    target = events[split - 1]
    window = int(ptr, 16)
    if target.app == "Control Strip Extension":
        # #3127: the idle hook can report Finder's window, then service UIDUMP
        # in the Control Strip context. Admit only the observed adjacent pair
        # and corroborate the extension window in this nonce's snapshot. This
        # corroborates the window observation and cannot authorize input.
        if (split < 2 or not target.win or int(target.win, 16) != window
                or target.title != front.title or target.modal
                or not 0 <= ticks - target.ticks < 30
                or target.ticks - events[split - 2].ticks != 1):
            return None
        extension = target
        target = events[split - 2]
    else:
        extension = None
        if (not target.win or int(target.win, 16) != window or front.title != title
                or not front.active or not front.visible or front.suspect):
            return None
    if (target.app != "Finder" or target.modal or target.title != title or not target.win
            or int(target.win, 16) == 0 or (extension and int(target.win, 16) == window)):
        return None
    # A newer modal, different window, or unrelated app invalidates the
    # observation even if it arrived while the host was reading the snapshot.
    for event in events[split:]:
        if not event.modal and (event.app, event.win, event.title) == (
                target.app, target.win, target.title):
            continue
        if extension is None or event.modal or (event.app, event.win, event.title) != (
                extension.app, extension.win, extension.title):
            return None
    return target


def _actionable_finder_window(log: str, snap: uidump.Snapshot, *,
                              observing_open: bool = False, read: dict | None = None) -> int | None:
    if read is not None:
        read.update(end_chars=len(log), reason=None, first_conflicting_app_row=None,
                    pending_app_fragment=None)
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (not snap.nonce or type(ticks) is not int or snap.raw.get("modalActive") is not False
            or not uidump.qualified_finder_owner(snap) or front is None or not front.active
            or not front.visible or front.suspect or front.is_dialog):
        if read is not None:
            read["reason"] = "snapshot-not-actionable"
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x0*[1-9a-fA-F][0-9a-fA-F]*", ptr):
        if read is not None:
            read["reason"] = "invalid-window-pointer"
        return None
    window = int(ptr, 16)
    # A qualified receipt supersedes older idle context samples. A later modal
    # or handoff still requires a new receipt, even if Finder is sampled again.
    complete, _, pending = log.rpartition("\n")
    if "[APP]" in pending:
        if read is not None:
            read.update(reason="pending-app-row", pending_app_fragment=pending[:512])
        return None
    conflict = None
    for line in reversed(complete.splitlines()):
        event = observe.parse_app(line)
        if event is None:
            continue
        if event.ticks < ticks:
            break
        # For observation only, a nonmodal Control Strip sample on its own
        # window does not undo a qualified Finder window read. Its idle
        # cadence varies between runs (#3127); it still vetoes keyboard input.
        if (observing_open and event.app == "Control Strip Extension" and not event.modal
                and event.win and int(event.win, 16) not in (0, window)):
            continue
        if (event.app != "Finder" or event.modal or event.title != front.title
                or not event.win or int(event.win, 16) != window):
            if read is None:
                return None
            # This read already vetoed input. Keep walking the same bounded
            # suffix to attribute the veto to the earliest conflict in log order.
            conflict = line
    if conflict is not None:
        read.update(reason="app-conflict", first_conflicting_app_row=conflict)
        return None
    return window


def _finder_reply_advanced(snap: uidump.Snapshot, before: uidump.Snapshot) -> bool:
    # The request nonce binds the reply; guest ticks keep the current-window
    # observation on the far side of the last pre-Open Finder receipt.
    ticks = snap.raw.get("ticks")
    return snap.nonce != before.nonce and type(ticks) is int and ticks > before.raw["ticks"]


def _app_suffix(log: str, boundary: str) -> list[observe.AppEvent]:
    suffix = log[len(boundary):]
    if boundary and not boundary.endswith("\n"):
        suffix = suffix.partition("\n")[2]
    return [event for line in suffix[:suffix.rfind("\n") + 1].splitlines()
            if (event := observe.parse_app(line)) is not None]


@dataclass(frozen=True)
class _FinderOpenEvidence:
    before: uidump.Snapshot
    log_at_dispatch: str
    title: str

    def saw_target(self, log: str) -> bool:
        # The dispatch byte boundary orders a possible Open even when APP
        # and the pre-command UIDUMP share a 60 Hz tick. Retrying is unsafe.
        return any(event.app == "Finder" and event.title == self.title
                   and event.ticks >= self.before.raw["ticks"]
                   for event in _app_suffix(log, self.log_at_dispatch))

    def matches(self, log: str, window: int, ticks: int) -> bool:
        # The pinned medium and parent constrain the requested path. APP and
        # UIDUMP expose window identity only, so require one new candidate in
        # this command's interval and never infer a directory ID or causality.
        for front in self.before.windows:
            ptr = front._d.get("ptr")
            if front.title == self.title or (
                    isinstance(ptr, str) and re.fullmatch(r"0x[0-9a-fA-F]+", ptr)
                    and int(ptr, 16) == window):
                return False
        for event in _app_suffix(self.log_at_dispatch, ""):
            if event.app == "Finder" and event.win and int(event.win, 16) == window:
                return False
        before_ticks = self.before.raw["ticks"]
        confirmed = False
        for event in _app_suffix(log, self.log_at_dispatch):
            same_window = bool(event.win) and int(event.win, 16) == window
            # A later matching receipt cannot restore a pointer's continuity
            # after Finder reported a different title or a modal at that address.
            if same_window and (event.modal or event.title != self.title):
                return False
            if event.app != "Finder":
                continue
            if event.title == self.title and event.ticks >= before_ticks:
                if not same_window:
                    return False
                if before_ticks < event.ticks <= ticks:
                    confirmed = True
        return confirmed

    def current_target(self, log: str, snap: uidump.Snapshot) -> int | None:
        front = snap.front_window()
        if front is None or front.title != self.title or not _finder_reply_advanced(snap, self.before):
            return None
        window = _actionable_finder_window(log, snap, observing_open=True)
        if window is not None and self.matches(log, window, snap.raw["ticks"]):
            return window
        return None


def _finder_input(runner: SlotRunner, vnc: Vnc, title: str, send, *,
                  window: int | None = None, retry: _FinderOpenEvidence | None = None
                  ) -> tuple[uidump.Snapshot, int, str | None]:
    """Send once with current Finder authority, or observe an already-open retry target."""
    deadline = time.monotonic() + 5.0
    with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                snap = uidump.snapshot(runner.dump_dir, timeout=remaining)
            except (uidump.ForegroundBudgetExpired, CensusUnmeasured):
                # The nonce's reply arrived but did not supply authority.
                time.sleep(0.2)
                continue
            except TimeoutError:
                # A host timeout leaves request completion unknown.
                break
            front = snap.front_window()
            if front is not None and (retry is None or _finder_reply_advanced(snap, retry.before)):
                if retry is not None and front.title == retry.title:
                    current = retry.current_target(runner.log_text(), snap)
                    if current is not None and time.monotonic() < deadline:
                        return snap, current, None
                elif front.title == title:
                    current = _actionable_finder_window("", snap)
                    if current is not None and window in (None, current):
                        try:
                            log = _dispatch_finder_input(
                                runner, vnc, snap, current, send, deadline=deadline, retry=retry)
                        except _FinderInputRefused:
                            # A final APP veto precedes transport. A fresh receipt
                            # can try again within the same deadline.
                            pass
                        else:
                            return snap, current, log
            time.sleep(0.2)
    raise RuntimeError(f"fresh actionable Finder receipt required for {title!r}")


class _FinderInputRefused(RuntimeError):
    pass


def _dispatch_finder_input(runner: SlotRunner, vnc: Vnc, snap: uidump.Snapshot,
                           window: int, send, *, deadline: float,
                           retry: _FinderOpenEvidence | None = None, close: dict | None = None) -> str:
    # Use the existing outer lease action exactly once. Calling the wrapped
    # VNC method here would add another lease check after the final APP veto.
    if isinstance(vnc, LeaseBoundClient):
        if vnc.runner is not runner:
            raise LifecycleLeaseError("Finder input client is bound to a different slot runner")
        vnc = vnc.client

    def dispatch(log):
        read = None
        if close is not None:
            read = close["final_guard"] = {}
        reason = None
        if _actionable_finder_window(log, snap, read=read) != window:
            reason = "final-window-refused"
        elif retry is not None and retry.saw_target(log):
            reason = "retry-target-observed"
        elif time.monotonic() >= deadline:
            reason = "final-deadline-expired"
        if reason is not None:
            if close is not None:
                close["decision"] = reason
            raise _FinderInputRefused(
                f"fresh actionable Finder receipt required for {snap.front_window().title!r}")
        if close is not None:
            close["dispatch"] = "key-call-entered"
        send(vnc)
        if close is not None:
            close["dispatch"] = "key-call-returned"
        return log

    return runner.action_with_log(dispatch)


def _open_app_from_finder(runner: SlotRunner, vnc: Vnc, window: tuple[str, int],
                          name: str, *, delay: float) -> None:
    title, ptr = window
    _finder_input(runner, vnc, title, lambda client: client.type_text(name, delay=0.06), window=ptr)
    time.sleep(uidump.FINDER_SELECT_SETTLE)
    _finder_input(runner, vnc, title, lambda client: client.key("super-o"), window=ptr)
    time.sleep(delay)


def _settle_qualified_finder_desktop(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    deadline = time.monotonic() + 60.0
    closed = set()
    # At the normal poll cadence this covers all 60 seconds. Cap the retained
    # records independently of cadence and report any omitted observations.
    limit = 320
    samples = []
    omitted = 0
    outcome = "interrupted"
    pending_progress = None

    def note_progress(window, entry):
        nonlocal pending_progress
        if pending_progress is None:
            return
        before_ptr, before = pending_progress
        observation = {key: entry[key] for key in ("nonce", "ticks", "window")}
        if before["next_actionable_window"] is None:
            before["next_actionable_window"] = observation
        if window != before_ptr or entry["window"]["title"] != before["window"]["title"]:
            before["first_actionable_window_change"] = observation
            pending_progress = None

    try:
        with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
            while (remaining := deadline - time.monotonic()) > 0:
                action_deadline = min(deadline, time.monotonic() + 5.0)
                entry = dict(nonce=None, ticks=None, window=None, precheck=None, final_guard=None,
                             decision="snapshot-interrupted", dispatch="not-attempted")
                if len(samples) < limit:
                    samples.append(entry)
                else:
                    omitted += 1
                try:
                    snap = uidump.snapshot(runner.dump_dir, timeout=min(3.0, remaining))
                except (uidump.ForegroundBudgetExpired, CensusUnmeasured) as exc:
                    entry.update(decision="foreground-refused", detail=str(exc))
                    if isinstance(exc, uidump.ForegroundBudgetExpired):
                        entry.update(decision="foreground-budget-expired", nonce=exc.nonce,
                                     ticks=exc.receipt.get("ticks"))
                    time.sleep(0.2)
                    continue
                except TimeoutError as exc:
                    entry.update(decision="snapshot-timeout", detail=str(exc))
                    continue
                front = snap.front_window()
                entry.update(nonce=snap.nonce, ticks=snap.raw.get("ticks"),
                             window=None if front is None else dict(
                                 ptr=front._d.get("ptr"), title=front.title,
                                 window_class=front.window_class),
                             decision="precheck-read-interrupted")
                entry["precheck"] = {}
                # Close candidates get their APP check inside the lease action.
                # Reading it twice would consume two process scans on the short
                # interval between a Finder reply and a Control Strip callback.
                window = _actionable_finder_window("", snap, read=entry["precheck"])
                check_log = window is not None and (front.title == "Desktop" or window in closed)
                if check_log:
                    window = _actionable_finder_window(runner.log_text(), snap, read=entry["precheck"])
                    if window is not None:
                        note_progress(window, entry)
                entry["precheck"]["app_checked"] = check_log
                in_time = window is not None and time.monotonic() < deadline
                if window is None:
                    entry["decision"] = "precheck-refused"
                elif not in_time:
                    entry["decision"] = "precheck-deadline-expired"
                elif front.title == "Desktop":
                    entry["decision"] = outcome = "desktop-observed"
                    return
                # The installed SimpleText medium restores these Finder windows
                # after READY (#3127). Close each observed window at most once
                # so a late handoff cannot redirect a queued shortcut.
                elif (front.title not in ("AppleWorks 6", "Applications (Mac OS 9)", "untitled")
                      or front.window_class != "document"):
                    entry["decision"] = "window-outside-close-policy"
                    if pending_progress is not None:
                        checked = _actionable_finder_window(runner.log_text(), snap,
                                                           read=entry["precheck"])
                        entry["precheck"]["app_checked"] = True
                        if checked is not None:
                            note_progress(checked, entry)
                elif window in closed:
                    entry["decision"] = "close-already-sent"
                else:
                    entry["decision"] = "guarded-action-interrupted"
                    try:
                        _dispatch_finder_input(
                            runner, vnc, snap, window, lambda client: client.key("super-w"),
                            deadline=action_deadline, close=entry)
                    except _FinderInputRefused:
                        pass  # A handoff needs a new receipt. No Close was sent.
                    except BaseException as exc:
                        entry["error_type"] = type(exc).__name__
                        raise
                    else:
                        note_progress(window, entry)
                        closed.add(window)
                        entry.update(decision="close-dispatched", next_actionable_window=None,
                                     first_actionable_window_change=None)
                        pending_progress = (window, entry)
                        time.sleep(1.0)
                        continue
                time.sleep(0.2)
        outcome = "settle-timeout"
        raise RuntimeError("qualified Finder did not settle to Desktop within 60s")
    finally:
        # Persist only after the settle loop exits. These host observations
        # establish a key call and later window reads, with guest delivery
        # and causality unmeasured. Null means the observation is missing.
        try:
            (artifacts / "startup-close.json").write_text(json.dumps(dict(
                schema_version=1, outcome=outcome, samples=samples, omitted_samples=omitted,
                log_boundary_unit="decoded characters", guest_key_delivery="UNMEASURED",
            ), indent=2) + "\n")
        except OSError as exc:
            print(f"startup Close receipt UNMEASURED: {exc}", file=sys.stderr)


def _vmon_finder_front(snap: uidump.Snapshot, title: str) -> bool:
    """Require a current Finder receipt; old APP lines cannot certify VM-on UI."""
    front = snap.front_window()
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    return (snap.raw.get("sysVersion") == "9.2.2" and not snap.modal_active
            and "Special" in menus and front is not None and front.title == title
            and front.active and front.visible and not front.suspect
            and not front.is_dialog)


def _vmon_file_open_enabled(snap: uidump.Snapshot) -> bool:
    if snap.menu_bar is None:
        return False
    return any(item.text == "Open" and item.enabled
               for menu in snap.menu_bar.menus if menu.title == "File"
               for item in menu.items)


def _vmon_indexing_progress(snap: uidump.Snapshot) -> bool:
    """Admit passive startup waiting for the observed FBC progress window."""
    front = snap.front_window()
    dialogs = [window for window in snap.windows if window.visible and window.is_dialog]
    about = any(item.text == "About Find by Content Indexing"
                for menu in snap.menu_bar.menus if menu.role == "apple"
                for item in menu.items) if snap.menu_bar else False
    return (snap.raw.get("sysVersion") == "9.2.2"
            and snap.raw.get("modalActive") is False and about
            and front is not None and dialogs == [front]
            and front.title == "Indexing Progress" and front.window_class == "dialog"
            and front.active and not front.suspect and front.wdef_variant == 0
            and any(item.type == "button" and item.text == "Cancel" for item in front.items)
            and any(item.type == "control" and item.text == "Progress bar" for item in front.items))


def _vmon_disk_label_selected(frame: Path) -> bool:
    """Recognize this pinned medium's inverse `untitled` label, not generic icons.

    W13's six rendered frames and W14's preaction frame have black label
    corners with a white glyph. Their READY/blank controls do not. Combined
    with exact OCR and Finder File/Open, this admits an already-selected disk
    without typing into a task that may take the foreground mid-keystroke.
    """
    with Image.open(frame) as captured:
        if captured.size != (640, 480):
            return False
        rgb = captured.convert("RGB")
        return (rgb.getpixel((572, 65)) == (0, 0, 0)
                and rgb.getpixel((610, 65)) == (0, 0, 0)
                and rgb.getpixel((590, 65)) == (255, 255, 255))


_AF0_LIVE = re.compile(r"\[UI-AUTH\] AF0-LIVE t_ms=\d+ phase=\d+ from=\w+ to=([0-9a-f]{4})")


def _post_ready_dserr(log: str) -> str | None:
    """First post-READY $AF0 transition to a real error code, if the log has one."""
    ready = log.rfind("[READY]")
    if ready < 0:
        return None
    for match in _AF0_LIVE.finditer(log, ready):
        if match.group(1) not in ("0000", "ffff"):
            return match.group(1)
    return None


def _coherent_vmon_dserr_check(log: str) -> dict[str, object]:
    """Authenticate DSErrCode [$AF0] as measured and clean across a Coherent VM-on run."""
    transitions = [match.group(1) for match in _AF0_LIVE.finditer(log)]
    if not transitions:
        raise RuntimeError(
            "Coherent VM-on run recorded no [UI-AUTH] AF0-LIVE samples (DSErr unmeasured)")
    bad = next((code for code in transitions if code not in ("0000", "ffff")), None)
    if bad is not None:
        raise RuntimeError(f"Coherent VM-on DSErrCode non-zero transition: {bad}")
    if transitions[-1] != "0000":
        raise RuntimeError(
            f"Coherent VM-on final DSErrCode transition was not clean: {transitions[-1]}")
    return {"status": "clean", "transitions": transitions}


def _verify_coherent_vmon_log(log: str) -> dict[str, object]:
    """Verify Coherent Memory VM-on witnesses and fail closed on wrong-arm contamination."""
    lines = log.splitlines()
    if any("[VM-STATE] decision=declined" in line for line in lines):
        raise RuntimeError("Coherent VM-on arm unexpectedly declined guest VM")
    if any(line.startswith("[NW-VM-SHADOW] INSTALLED ") for line in lines):
        raise RuntimeError(
            "Coherent VM-on arm unexpectedly fell back to Routed [NW-VM-SHADOW] INSTALLED")
    architecture = next(
        (line for line in lines
         if line.startswith("[ARCHITECTURE] architecture=coherent ") and "vm=on" in line),
        None,
    )
    if architecture is None:
        raise RuntimeError(
            "Coherent VM-on log missing [ARCHITECTURE] architecture=coherent ... vm=on")
    vm_state = next(
        (line for line in lines if line.startswith("[VM-STATE] state=guest-controlled")),
        None,
    )
    if vm_state is None:
        raise RuntimeError("Coherent VM-on log missing [VM-STATE] state=guest-controlled")
    wp3_edp = next((line for line in lines if line.startswith("[WP3-EDP] ACTIVE ")), None)
    if wp3_edp is None:
        raise RuntimeError("Coherent VM-on log missing [WP3-EDP] ACTIVE")
    vm_shadow = next(
        (line for line in lines if line.startswith("[XLATE] VM-SHADOW DECLINED ")),
        None,
    )
    if vm_shadow is None:
        raise RuntimeError("Coherent VM-on log missing [XLATE] VM-SHADOW DECLINED")
    dserr = _coherent_vmon_dserr_check(log)
    return {
        "architecture": architecture,
        "vm_state": vm_state,
        "wp3_edp": wp3_edp,
        "vm_shadow": vm_shadow,
        "dserr": dserr,
    }


def _vmon_restoration_seen(log: str) -> bool:
    """This Photoshop medium restores AppleWorks after the FBC Finder handoff."""
    ready = log.rfind("[READY]")
    if ready < 0:
        return False
    fbc_seen = False
    desktop_seen = False
    for line in log[ready:].splitlines():
        event = observe.parse_app(line)
        if event is None:
            continue
        if event.app == "FBC Indexing Scheduler":
            fbc_seen = True
        elif event.app == "Finder" and event.title == "Desktop":
            desktop_seen = True
        elif (fbc_seen and desktop_seen and event.app == "Finder"
              and event.title == "AppleWorks 6"):
            # Startup tasks can run after Finder restores its saved window:
            # the #2337 history attempt observed Desktop/AppleWorks/FBC/AppleWorks.
            # Require a fresh Finder return after both witnesses, without
            # assuming FBC precedes Desktop. This only admits the subsequent
            # live UIDUMP, rendered-icon and menu checks; it is not action authority.
            return True
    return False


def _vmon_wait_actionable_desktop(runner: SlotRunner, vnc: Vnc,
                                  artifacts: Path, deadline: float) -> uidump.Snapshot:
    """Wait past this medium's saved-window restoration and visible icon draw.

    W12 saw two valid Desktop UIDUMPs while the screen still had no icons, then
    FBC and AppleWorks changed the front window. UI structure alone does not
    show Finder's icons; the OCR frame is a separate rendered-disk witness.
    """
    def pause(seconds):
        time.sleep(min(seconds, max(0.0, deadline - time.monotonic())))

    while time.monotonic() < deadline and not _vmon_restoration_seen(runner.log_text()):
        runner.verify(require_live=True)
        pause(0.5)
    if not _vmon_restoration_seen(runner.log_text()):
        # This wait reads only the log, so check the log's own guest-error
        # record before calling the timeout censored.
        error = _post_ready_dserr(runner.log_text())
        if error is not None:
            raise RuntimeError(f"Finder DSErrCode changed during startup: {error}")
        raise ReadinessUnmeasured("Finder FBC/AppleWorks restoration not observed within 360s")

    stable: list[tuple[str, int, str]] = []
    closed = 0
    visual_attempt = 0
    indexing_observed = False

    def read(*, timeout):
        runner.verify(require_live=True)
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Finder desktop deadline expired before read")
        try:
            snap = uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except (uidump.SnapshotUnavailable, TimeoutError):
            runner.verify(require_live=True)
            # Each UIDUMP gap breaks the three consecutive desktop witnesses.
            stable.clear()
            raise
        runner.verify(require_live=True)
        dserr = snap.raw.get("dserrCode")
        if (isinstance(dserr, dict) and dserr.get("status") == "readable"
                and dserr.get("valueHex") not in ("0000", "ffff")):
            raise RuntimeError(f"Finder DSErrCode changed during startup: {dserr['valueHex']}")
        # Fatal observations keep precedence even on the final transport reply.
        if (any(window.visible and window.is_dialog for window in snap.windows)
                and not _vmon_indexing_progress(snap)):
            (artifacts / "00-vmon-startup-dialog.json").write_text(
                json.dumps(snap.raw, indent=2) + "\n")
            raise RuntimeError("Finder dialog blocked post-READY startup")
        return snap

    def actionable(snap):
        nonlocal closed, visual_attempt, indexing_observed
        if any(window.visible and window.is_dialog for window in snap.windows):
            # The only admitted dialog is FBC indexing. Record it once and
            # wait passively; a progress window never authorizes Finder input.
            if not indexing_observed:
                (artifacts / "00-vmon-startup-indexing.json").write_text(
                    json.dumps(snap.raw, indent=2) + "\n")
                indexing_observed = True
            stable.clear()
            pause(0.5)
            return False
        front = snap.front_window()
        if (front is not None and front.title != "Desktop" and closed < 8
                and _vmon_finder_front(snap, front.title)
                and front.window_class == "document"):
            # Bind the actual wire call first. Lookup and slot verification
            # can both consume the deadline or reveal a successor generation.
            press = vnc._client.keyPress

            def close():
                nonlocal closed
                if time.monotonic() < deadline:
                    press("super-w")
                    closed += 1

            runner.action(close)
            stable.clear()
            pause(0.5)
            return False
        if not _vmon_finder_front(snap, "Desktop"):
            stable.clear()
            pause(0.5)
            return False
        ticks = snap.raw.get("ticks")
        ptr = snap.raw.get("windows", [{}])[snap.front_index].get("ptr")
        nonce = snap.raw.get("nonce")
        if (not isinstance(ticks, int) or not isinstance(ptr, str)
                or not isinstance(nonce, str) or not nonce):
            stable.clear()
            return False
        if stable and (ptr != stable[-1][2]
                       or not 0 < ((ticks - stable[-1][1]) & 0xffffffff) < 0x80000000):
            stable.clear()
        if nonce in {item[0] for item in stable}:
            stable.clear()
        stable.append((nonce, ticks, ptr))
        if len(stable) < 3:
            return False
        frame = artifacts / f"00-vmon-desktop-visual-{visual_attempt}.png"
        label = artifacts / f"00-vmon-desktop-label-{visual_attempt}.png"
        visual_attempt += 1
        vnc.capture(str(frame))
        runner.verify(require_live=True)
        with Image.open(frame) as captured:
            if captured.size != (640, 480):
                raise RuntimeError(f"VM-on disk-label crop has unmeasured screen size "
                                   f"{captured.size}")
            crop = captured.convert("RGB").crop(VMON_DISK_LABEL_CROP)
            crop.resize((crop.width * 6, crop.height * 6),
                        Image.Resampling.NEAREST).save(label)
        try:
            text = ocr.read(label, psm=7)
        except ocr.OcrUnavailable:
            raise
        except ocr.OcrUnmeasured as exc:
            # One unreadable frame: keep sampling inside the unchanged 360 s readiness bound.
            text, failed = None, str(exc)
        (artifacts / f"00-vmon-desktop-visual-{visual_attempt - 1}.txt").write_text(
            text if text is not None else failed)
        if text is not None and text.strip().lower() == "untitled":
            runner.verify(require_live=True)
            return time.monotonic() < deadline
        stable.clear()
        pause(1.0)
        return False

    try:
        return waits.wait_for_snapshot(
            read, actionable, step="photoshop_vmon_rendered_desktop",
            timeout=max(0.0, deadline - time.monotonic()),
            snapshot_timeout=3.0, poll=0, capture_bundle_on_failure=False,
            clock=time.monotonic, sleep=time.sleep,
        )
    except waits.WaitTimeoutError as exc:
        raise ReadinessUnmeasured(
            f"rendered Finder desktop did not stabilize within 360s: {exc}") from exc


def _vmon_open_boot_volume(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           component: str, before: uidump.Snapshot) -> None:
    """Make the first Finder action only after selection and Open are observable."""
    old_front = before.raw.get("windows", [{}])[before.front_index].get("ptr")
    def read(*, timeout):
        return uidump.snapshot(runner.dump_dir, timeout=timeout)

    def wait(step, predicate, budget=10.0, reader=read):
        return waits.wait_for_snapshot(
            reader, predicate, step=step, timeout=budget,
            snapshot_timeout=3.0, poll=0.05,
            lease=lambda: runner.verify(require_live=True),
            capture_bundle_on_failure=False, clock=time.monotonic, sleep=time.sleep,
        )

    # Control Strip can briefly own the foreground. Refresh under the live
    # lease until Finder owns it again before authorizing disk selection.
    try:
        before = wait("photoshop_vmon_preselection_desktop",
                      lambda snap: _vmon_finder_front(snap, "Desktop"))
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Finder Desktop not current before disk selection: {exc}") from exc
    new_front = before.raw.get("windows", [{}])[before.front_index].get("ptr")
    if old_front != new_front:
        raise RuntimeError("Finder Desktop changed after visual readiness capture")
    preaction_frame = artifacts / "00-vmon-disk-preaction.png"
    vnc.capture(str(preaction_frame))
    old_ptrs = {window.get("ptr") for window in before.raw.get("windows", [])}
    def desktop_open(snap):
        return _vmon_finder_front(snap, "Desktop") and _vmon_file_open_enabled(snap)

    if _vmon_file_open_enabled(before):
        if not _vmon_disk_label_selected(preaction_frame):
            raise RuntimeError("Finder Open is enabled without selected untitled pixels")
        selected = before
    else:
        vnc.type_text(component.split(" (", 1)[0], delay=0.06)
        try:
            selected = wait("photoshop_vmon_disk_selection", desktop_open)
        except waits.WaitTimeoutError as exc:
            raise RuntimeError(f"Finder did not enable File/Open for selected boot disk: {exc}") from exc
    (artifacts / "00-vmon-disk-selected.json").write_text(
        json.dumps(selected.raw, indent=2) + "\n")
    selected_frame = artifacts / "00-vmon-disk-selected.png"
    vnc.capture(str(selected_frame))
    if not _vmon_disk_label_selected(selected_frame):
        raise RuntimeError("Finder Open enabled without selected untitled pixels")

    # Control Strip can become front between the screenshot and the shortcut.
    # Require one more current Finder/Open receipt, without repeating typing.
    selected_ptr = selected.raw.get("windows", [{}])[selected.front_index].get("ptr")

    def same_selected_desktop(snap):
        return (desktop_open(snap)
                and snap.raw.get("windows", [{}])[snap.front_index].get("ptr") == selected_ptr)

    try:
        wait("photoshop_vmon_disk_preopen", same_selected_desktop)
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Finder selected disk lost current Desktop/Open before command: {exc}") from exc

    # This is the one command-key Open attempt for the first disk. A retry
    # could act after a late startup window change and open a different icon.
    vnc.key("super-o")
    command_sent_mono = time.monotonic()
    stable: list[tuple[str, int, str]] = []
    last_reply: uidump.Snapshot | None = None
    read_errors: dict[str, str] = {}

    def read_window(*, timeout):
        # The predicate sees only completed snapshots. A gap must invalidate
        # the previous window witness before the shared wait retries the read.
        try:
            return read(timeout=timeout)
        except (uidump.SnapshotUnavailable, TimeoutError) as exc:
            stable.clear()
            key = "last_timeout" if isinstance(exc, TimeoutError) else "last_refusal"
            read_errors[key] = str(exc) or type(exc).__name__
            raise

    def opened_window(snap):
        nonlocal last_reply
        last_reply = snap
        if not _vmon_finder_front(snap, component):
            stable.clear()
            return False
        front = snap.front_window()
        assert front is not None
        ptr = snap.raw.get("windows", [{}])[snap.front_index].get("ptr")
        ticks = snap.raw.get("ticks")
        nonce = snap.raw.get("nonce")
        if (not isinstance(ptr, str) or ptr in old_ptrs
                or not isinstance(ticks, int) or not isinstance(nonce, str)):
            stable.clear()
            return False
        if stable and (ptr != stable[-1][2]
                       or not 0 < ((ticks - stable[-1][1]) & 0xffffffff) < 0x80000000):
            stable.clear()
        if nonce in {item[0] for item in stable}:
            stable.clear()
        stable.append((nonce, ticks, ptr))
        return len(stable) >= 2

    try:
        snap = wait("photoshop_vmon_disk_opened", opened_window,
                    VMON_FINDER_OPEN_TIMEOUT, read_window)
    except waits.WaitTimeoutError as exc:
        timeout_error = exc
    else:
        (artifacts / "00-vmon-disk-open.json").write_text(
            json.dumps(snap.raw, indent=2) + "\n")
        vnc.capture(str(artifacts / "00-vmon-disk-open.png"))
        return
    # An enabled menu and selected pixels only prove the state before Cmd-O.
    # Retain what the guest and screen showed at the bound so a lost shortcut,
    # transient foreground task, and slow window can be distinguished later.
    # The two observations are sequential, not one atomic guest snapshot.
    evidence: dict[str, object] = {
        "status": "OPEN_NOT_AUTHENTICATED",
        **read_errors,
        "command": "super-o",
        "bound_seconds": VMON_FINDER_OPEN_TIMEOUT,
        "elapsed_seconds": time.monotonic() - command_sent_mono,
        "last_ui_reply": last_reply.raw if last_reply is not None else None,
        "frame": "00-vmon-disk-open-timeout.png",
        "frame_after_ui_reply": last_reply is not None,
    }
    try:
        vnc.capture(str(artifacts / "00-vmon-disk-open-timeout.png"))
        evidence["frame_status"] = "CAPTURED"
    except (LifecycleLeaseError, guards.GuardTrippedError):
        raise
    except Exception as exc:
        evidence["frame_status"] = "UNMEASURED"
        evidence["frame_error"] = str(exc)
    (artifacts / "00-vmon-disk-open-timeout.json").write_text(
        json.dumps(evidence, indent=2) + "\n")
    raise RuntimeError(f"Finder boot disk did not open within 60s after selected Open: {timeout_error}") from timeout_error


def _open_private_unix(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    """The private VM-off medium's rendered Desktop, not its early READY shell."""
    if "[EXTFS-NEWWORLD] install mounted" not in runner.log_text().splitlines():
        raise RuntimeError("private Unix navigation has no actual ExtFS mount witness")
    # The pinned Photoshop medium restores AppleWorks after the blank READY
    # Desktop (retained final2). Other media without that witness refuse.
    # Only the VM-independent current-UIDUMP Finder/menu predicates are shared
    # with VM-on; its FBC gate, timing and untitled selection pixels are not.
    # The observed 640x480 Unix label is a rendering witness only, not selection
    # or file identity; the exact opened-window/document guards still decide those.
    deadline = time.monotonic() + 60.0
    seen: set[str] = set()
    last_ticks = None
    stable = []
    pending_close = None
    closed = 0
    ordinal = 0

    last_refusal = None
    completed = (uidump.SnapshotUnavailable, uidump.ForegroundBudgetExpired)

    def remaining():
        budget = deadline - time.monotonic()
        if budget <= 0:
            raise RuntimeError("private Unix navigation did not authenticate within 60s")
        return budget

    def fresh(*, timeout=3.0):
        nonlocal last_ticks, ordinal, last_refusal

        def query():
            try:
                return uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining()))
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                # A completed refusal or silent transport still has to cross
                # action's post-read ownership check before it can be scored.
                return exc

        snap = runner.action(query)
        if isinstance(snap, completed):
            nonce = (snap.nonce if isinstance(snap, uidump.ForegroundBudgetExpired)
                     else snap.raw.get("nonce"))
            if not isinstance(nonce, str) or not nonce or nonce in seen:
                raise RuntimeError("private Unix refusal lacks a fresh completed nonce") from snap
            seen.add(nonce)
            last_refusal = snap
            stable.clear()
            raise snap
        if isinstance(snap, TimeoutError):
            # No matching done receipt: another request could overwrite the
            # pending nonce. Preserve the transport exception and its cause.
            if last_refusal is not None:
                nonce = (last_refusal.nonce if isinstance(last_refusal, uidump.ForegroundBudgetExpired)
                         else last_refusal.raw["nonce"])
                snap.private_unix_refusal = f"previous completed refusal ({nonce}): {last_refusal}"
                raise snap from last_refusal
            raise snap
        ordinal += 1
        (artifacts / f"private-unix-ui-{ordinal}.json").write_text(json.dumps(snap.raw, indent=2)+"\n")
        nonce, ticks = snap.raw.get("nonce"), snap.raw.get("ticks")
        if (not isinstance(nonce, str) or not nonce or nonce in seen
                or type(ticks) is not int or (last_ticks is not None
                    and not 0 < ((ticks-last_ticks) & 0xffffffff) < 0x80000000)):
            return None
        seen.add(nonce)
        last_ticks = ticks
        error = snap.raw.get("dserrCode", {})
        if (error.get("status") != "readable" or error.get("valueHex") not in ("0000", "ffff")):
            raise RuntimeError("private Unix navigation lacks clean readable DSErrCode")
        screen = snap.raw.get("screen", {})
        if (screen.get("width"), screen.get("height")) != (640, 480):
            raise RuntimeError("private Unix navigation has unmeasured screen dimensions")
        if not uidump.qualified_finder_owner(snap):
            return None
        return snap

    def send(name, snap, callback):
        if not uidump.qualified_finder_owner(snap):
            raise RuntimeError("private Unix input lacks qualified frontmost Finder")
        if time.monotonic() >= deadline:
            raise RuntimeError("private Unix action exceeded its 60s bound")
        with (artifacts/"private-unix-actions.jsonl").open("a") as receipt:
            receipt.write(json.dumps({"action": name, "before_nonce": snap.raw["nonce"],
                "before_ticks": snap.raw["ticks"], "monotonic": time.monotonic()})+"\n")
        callback()

    class KeyboardGuard:
        def action(self, callback):
            def dispatch():
                remaining()
                return callback()
            return runner.action(dispatch)

    keyboard = vnc.guarded_keyboard(KeyboardGuard())

    def rendered_unix(stem):
        stem += f"-{ordinal}"
        frame, label = artifacts/(stem+".png"), artifacts/(stem+"-label.png")
        vnc.capture(str(frame))
        if time.monotonic() >= deadline:
            return False
        with Image.open(frame) as image:
            if image.size != (640, 480):
                raise RuntimeError("private Unix frame has unmeasured dimensions")
            crop = image.convert("RGB").crop((566, 120, 625, 139))
            crop.resize((crop.width*6, crop.height*6), Image.Resampling.NEAREST).save(label)
        try:
            text = ocr.read(label, psm=7, timeout=min(5.0, remaining()))
        except ocr.OcrUnmeasured:
            return False
        (artifacts/(stem+"-label.txt")).write_text(text)
        return text.strip() == "Unix"

    def wait(step, read, matches):
        try:
            result = waits.wait_for_snapshot(
                read, matches, step=step, timeout=remaining(), poll=.1,
                snapshot_timeout=3.0, transient_exceptions=completed,
                capture_bundle_on_failure=False, clock=time.monotonic, sleep=time.sleep,
            )
            runner.verify(require_live=True)
            remaining()
            return result
        except waits.WaitTimeoutError as exc:
            raise RuntimeError(
                f"private Unix navigation did not authenticate within 60s: {exc}") from exc

    def restoration_read(*, timeout):
        # No input while startup restoration is still unobserved. Unlike VM-on,
        # this retained trajectory has no FBC event, so do not borrow that gate.
        tail = runner.log_text().rsplit("[READY]", 1)
        restored = len(tail) == 2 and any(
            (event := observe.parse_app(line)) is not None and event.app == "Finder"
            and event.title == "AppleWorks 6" and not event.modal
            for line in tail[1].splitlines())
        return restored, fresh(timeout=timeout)

    authorized = None

    def restored_desktop(observation):
        nonlocal pending_close, closed, stable, authorized
        restored, snap = observation
        if snap is None or not restored:
            stable = []
            return False
        front = snap.front_window()
        if front is None or not _vmon_finder_front(snap, front.title):
            stable = []
            return False
        ptr = snap.raw["windows"][snap.front_index].get("ptr")
        if not isinstance(ptr, str):
            stable = []
            return False
        if pending_close == ptr:
            # An enabled Close before Cmd-W is not an acknowledgment. Never
            # queue another close into the same unacknowledged window.
            stable = []
            return False
        pending_close = None
        if front.title != "Desktop":
            close_enabled = snap.menu_bar is not None and any(
                item.text == "Close Window" and item.enabled
                for menu in snap.menu_bar.menus if menu.title == "File" for item in menu.items)
            if front.window_class != "document" or not close_enabled or closed >= 8:
                raise RuntimeError("private Unix cannot safely close the current Finder window")
            send("close", snap, lambda: keyboard.key("super-w"))
            pending_close = ptr
            closed += 1
            stable = []
            return False
        stable = stable[-2:] + [ptr]
        if len(stable) < 3 or len(set(stable)) != 1:
            return False
        if not rendered_unix("private-unix-desktop"):
            stable = []
            return False
        current = fresh()
        if (current is None or not _vmon_finder_front(current, "Desktop")
                or current.raw["windows"][current.front_index].get("ptr") != ptr):
            stable = []
            return False
        authorized = current
        return True

    wait("private_unix_restoration", restoration_read, restored_desktop)
    ptr = authorized.raw["windows"][authorized.front_index]["ptr"]
    send("select-Unix", authorized, lambda: keyboard.type_text("Unix", delay=.06))

    def selected_desktop(selected):
        if selected is None:
            return False
        if (not _vmon_finder_front(selected, "Desktop")
                or selected.raw["windows"][selected.front_index].get("ptr") != ptr):
            raise RuntimeError("Finder left Desktop during private Unix selection")
        return _vmon_file_open_enabled(selected)

    wait("private_unix_selection", fresh, selected_desktop)
    if not rendered_unix("private-unix-selected"):
        raise RuntimeError("private Unix label not rendered before Open")
    current = fresh()
    if (current is None or not _vmon_finder_front(current, "Desktop")
            or current.raw["windows"][current.front_index].get("ptr") != ptr
            or not _vmon_file_open_enabled(current)):
        raise RuntimeError("private Unix context changed before Open")
    send("open", current, lambda: keyboard.key("super-o"))
    wait("private_unix_opened", fresh,
         lambda snap: snap is not None and _vmon_finder_front(snap, "Unix"))



def _open_finder_path(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                      components: tuple[str, ...], *, vm_on: bool = False,
                      on_actionable_desktop=None, private_unix: bool = False,
                      qualified_navigation: bool = False):
    """Open a Finder path, returning its completed window on the qualified VM-off lane."""

    if qualified_navigation and (vm_on or private_unix):
        raise ValueError("qualified folder navigation requires the VM-off lifecycle lane")

    if private_unix:
        if vm_on or components != ("Unix",):
            raise RuntimeError("private Unix navigation is only the VM-off mount witness")
        return _open_private_unix(runner, vnc, artifacts)

    # VM-on Finder can publish READY before its startup work services another
    # UIDUMP request. Wait for a fresh guest reply before sending shortcuts:
    # queued input during that gap can act on a later, different window.
    desktop_receipt = None
    if vm_on:
        desktop = _vmon_wait_actionable_desktop(
            runner, vnc, artifacts, time.monotonic() + VMON_FINDER_UIDUMP_TIMEOUT)
        if on_actionable_desktop is not None:
            # READY can precede the W12 restoration/idle gap. Query only once
            # actionable Finder is authenticated, before the first disk input.
            desktop_receipt = on_actionable_desktop()
    elif qualified_navigation:
        _settle_qualified_finder_desktop(runner, vnc, artifacts)
    else:
        # WHY (technical, #2883): UIDUMP is answered only from the guest's
        # SynchIdleTime hook, so a request made while Finder is busy waits for
        # its next idle. On v02.28 VM-off the productivity disk restores its
        # AppleWorks 6 / Applications windows after READY, and the guest then
        # runs nap-free for 4-27 s of wall time (GCLK nap_s flat). Host load
        # stretches that window. A single 10 s request that raised on its
        # first miss failed two app lanes at load5 > 10 while Ticks ran
        # (V-AW1, V-ST2). Use the VM-on branch's rule instead: short requests,
        # a live-runner check each round, and no key until a fresh reply
        # shows Finder is not frontmost on Desktop. Re-sending Cmd-W into an
        # unanswered gap could close a window queued after it.
        # WHY (plain): a busy but healthy Finder gets the full 60 s to answer.
        # Limit: the 60 s bound is unchanged. A guest that never idles still
        # fails, and the message says no reply arrived, not that it hung.
        deadline = time.monotonic() + 60.0
        unanswered = False

        def verify():
            runner.verify(require_live=True)

        def read(*, timeout):
            nonlocal unanswered
            # Custody verification consumes the same 60s as Finder's reply.
            verify()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Desktop settle deadline expired before read")
            try:
                snap = uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
            except (TimeoutError, uidump.SnapshotUnavailable):
                verify()
                unanswered = True
                raise
            verify()
            return snap

        def desktop_or_close(snap):
            nonlocal unanswered
            unanswered = False
            desktop = _finder_front_is(runner, "Desktop", snap)
            if desktop:
                verify()
                return True

            # Resolving the transport method and verifying the slot may both
            # consume time. Admit only the bound raw call inside the action.
            key = vnc.key

            def close_before_deadline():
                if time.monotonic() < deadline:
                    key("super-w")

            runner.action(close_before_deadline)
            time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
            return False

        try:
            waits.wait_for_snapshot(
                read, desktop_or_close, step="photoshop_vmoff_desktop",
                timeout=max(0.0, deadline - time.monotonic()),
                snapshot_timeout=3.0, poll=0, capture_bundle_on_failure=False,
                clock=time.monotonic, sleep=time.sleep,
            )
        except waits.WaitTimeoutError as exc:
            message = ("Finder answered no UIDUMP request in the last part of the 60s "
                       "Desktop settle window" if unanswered else
                       "Finder UIDUMP did not settle to Desktop within 60s")
            raise RuntimeError(f"{message}: {exc}") from exc

    opened_window = None
    for component_index, component in enumerate(components):
        if vm_on and component_index == 0:
            # A matching Desktop may arrive after the slot changes hands.
            # Bind each read and recheck at each subsequent VNC dispatch.
            vnc = runner.guarded_client(vnc)
            with uidump.lease_bound_snapshots(runner.verify):
                _vmon_open_boot_volume(runner, vnc, artifacts, component, desktop)
            continue
        opened = False
        parent_title = "Desktop" if component_index == 0 else components[component_index - 1]
        parent_window = opened_window[1] if opened_window is not None else None
        evidence = None
        foreground_open = None
        refusals: list[str] = []
        last_timeout = None
        for attempt in range(3):
            if not qualified_navigation and attempt:
                try:
                    _wait_for_finder_front(runner, parent_title, 5.0, refusals)
                except waits.WaitTimeoutError as exc:
                    detail = " / ".join([*refusals, str(exc)])
                    raise RuntimeError(
                        f"Finder left parent {parent_title!r} while opening "
                        f"{component!r}: {detail}") from exc
            # Finder matches an icon incrementally. Avoid punctuation in a
            # displayed suffix such as "(Mac OS 9)", which can be interpreted
            # as command-key input by some classic keyboard layouts.
            selection_text = component.split(" (", 1)[0]
            if qualified_navigation:
                current, parent_window, selection_log = _finder_input(
                    runner, vnc, parent_title,
                    lambda client: client.type_text(selection_text, delay=0.06),
                    window=parent_window, retry=evidence)
                if selection_log is None:
                    foreground_open = current
                    opened_window = (component, parent_window)
                    opened = True
                    break
                # Qualified navigation must reauthenticate before Open.
                time.sleep(2.0)
                before_open, window, dispatch_log = _finder_input(
                    runner, vnc, parent_title, lambda client: client.key("super-o"),
                    window=parent_window, retry=evidence)
                if dispatch_log is None:
                    foreground_open = before_open
                    opened_window = (component, window)
                    opened = True
                    break
                evidence = _FinderOpenEvidence(before_open, dispatch_log, component)
                time.sleep(3.0)
            else:
                # The VM-on boot-volume step may already have wrapped VNC.
                # Guard the underlying keyPress for every character and Open.
                raw = vnc
                if isinstance(vnc, LeaseBoundClient):
                    if vnc.runner is not runner:
                        raise LifecycleLeaseError("Finder keyboard belongs to another slot runner")
                    raw = vnc.client
                uidump.finder_open(raw.guarded_keyboard(runner), selection_text)
            stem = f"00-finder-path-{component_index}-{attempt}"
            if not qualified_navigation:
                try:
                    opened = _wait_for_finder_front(runner, component, 10.0, refusals)
                except waits.WaitTimeoutError as exc:
                    last_timeout = exc
                _capture_state(vnc, runner.dump_dir, artifacts, stem)
            else:
                with uidump.lease_bound_snapshots(runner.verify):
                    snap = _capture_state(vnc, runner.dump_dir, artifacts, stem)
                if snap is not None:
                    log = runner.log_text()
                    # The transport can deliver Cmd-O before key() returns, so
                    # the Finder half of the observed pair can already be in the log.
                    target = _finder_opened(_app_suffix(log, dispatch_log), snap, component)
                    if target is not None and evidence.matches(log, int(target.win, 16), target.ticks):
                        opened_window = (target.title, int(target.win, 16))
                        opened = True
                        break
                deadline = time.monotonic() + 10.0
                with uidump.lease_bound_snapshots(runner.verify), uidump.foreground_snapshots():
                    while (remaining := deadline - time.monotonic()) > 0:
                        try:
                            snap = uidump.snapshot(runner.dump_dir, timeout=min(2.0, remaining))
                        except (TimeoutError, CensusUnmeasured):
                            snap = None
                        if snap is not None:
                            window = evidence.current_target(runner.log_text(), snap)
                            if window is not None:
                                runner.verify()
                                if time.monotonic() < deadline:
                                    foreground_open = snap
                                    opened_window = (component, window)
                                    opened = True
                                    break
                        time.sleep(0.2)
            if opened:
                break
            if attempt < 2:
                time.sleep(1.0 if qualified_navigation else 0.5)
        if not opened:
            message = f"Finder did not open path component {component!r}"
            if last_timeout is not None:
                detail = " / ".join([*refusals, str(last_timeout)])
                raise RuntimeError(f"{message}: {detail}") from last_timeout
            raise RuntimeError(message)
        if foreground_open is not None:
            (artifacts / f"{stem}-foreground.json").write_text(
                json.dumps(foreground_open.raw, indent=2, sort_keys=True) + "\n")
    return opened_window if qualified_navigation else desktop_receipt


def _record_failure_log(artifacts: Path, result: dict[str, object], log: str) -> None:
    result["sigsegv"] = "SIGSEGV" in log
    # #1884/#1882: separate "the guest branched to a PC with no host page" from a generic
    # emulator fault. None is absence of the named line, not proof of a non-wild crash.
    result["guest_fetch_fault"] = observe.guest_fetch_fault(log)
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
        coherent_prov["af0_transitions"] = [m.group(1) for m in _AF0_LIVE.finditer(log)]
    (artifacts / "emulator.log").write_text(log)


def _qualify_vm(log: str, *, vmon: bool, source: Path) -> dict:
    # Both admitted VM-on profiles explicitly request =0. Only the canonical
    # benchmark medium has a known VM request; private inputs can save VM off.
    policy = vm_policy.GUEST_CONTROLLED if vmon else vm_policy.HYBRID
    pin = "NS_M18_GUEST_VM_OFF=0" if vmon else vm_policy.PIN_HYBRID_ASSIGNMENT
    failures = vm_policy.policy_failures(
        log, expect=policy, disk_asks_for_vm=True if source == DEFAULT_DISK.resolve() else None)
    evidence = vm_policy.read(log)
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
        session.clone_disk(source, output, allow_full_copy=False)
    except session.CloneRefused as exc:
        raise RuntimeError(f"could not clone Photoshop disk: {exc}") from None


def _observe_vmon_app_phase(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                            since: int, timeout: float, phase_started: float,
                            evidence: dict[str, object], *,
                            first_modal: bool, census_accept=None,
                            phase_prefix: str | None = None) -> float | None:
    """Observe the opt-in VM-on wait without turning UI observations into a gate.

    APP and UIDUMP both require SynchIdleTime; VNC does not. W15 kept executing
    after its last completed idle, so an APP timeout alone cannot establish a
    Photoshop hang. Keep one request pending until its matching reply arrives:
    replacing timed-out requests would discard a slow guest's eventual reply.
    """
    started = time.monotonic()
    deadline = started + timeout
    dump_dir = Path(runner.dump_dir)
    request_path = dump_dir / "ns_ui.req"
    frames: list[dict[str, object]] = []
    requests: list[dict[str, object]] = []
    prefix = phase_prefix or ("02-first-modal" if first_modal else "05-quit")
    evidence.update({
        "acceptance": ("APP Adobe Photoshop modal=1 only" if first_modal else
                       "none; process exit witness unavailable"),
        "scope": "diagnostic; UIDUMP delivery requires guest idle, not app progress",
        "interval_s": VMON_LAUNCH_EVIDENCE_INTERVAL,
        "periodic_limit": VMON_LAUNCH_EVIDENCE_LIMIT,
        "frames": frames, "requests": requests,
    })
    if census_accept is not None:
        evidence.update(acceptance="complete nonce-bound Process Manager census contract",
                        scope="sequential guest queries; live trap safety not inferred from fixtures")
    pending: dict[str, object] | None = None
    pending_query: uidump.ProcessCensusRequest | None = None
    next_capture = started
    elapsed = None
    timed_out = "FIRST_MODAL_TIMEOUT" if first_modal else "QUIT_COMPLETION_UNMEASURED"
    outcome = timed_out
    app_cursor = since
    if not first_modal:
        evidence.update(app_events=[], app_events_total=0, app_events_dropped=0,
                        app_scope="logged current-process changes; silence does not prove exit",
                        finder_context_events=0, photoshop_context_events=0,
                        photoshop_modal_events=0)

    def save() -> None:
        (artifacts / f"{prefix}-evidence.json").write_text(
            json.dumps(evidence, indent=2, sort_keys=True) + "\n")

    def capture(label: str) -> None:
        frame: dict[str, object] = {
            "path": f"{prefix}-{label}.png",
            "requested_elapsed_s": time.monotonic() - phase_started,
        }
        try:
            vnc.capture(str(artifacts / str(frame["path"])))
            frame["status"] = "CAPTURED"
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            # A failed frame must not hide the APP outcome, but a lease refusal
            # must propagate so evidence from another guest is never admitted.
            frame.update(status="CAPTURE_UNAVAILABLE", error=str(exc))
        frame["completed_elapsed_s"] = time.monotonic() - phase_started
        frames.append(frame)

    def poll_reply() -> None:
        nonlocal pending, pending_query, elapsed, outcome
        if pending is None:
            return
        if pending_query is not None:
            runner.verify()
            try:
                reply = pending_query.poll()
            except (OSError, ValueError) as exc:
                runner.verify()
                # Preserve malformed bytes too; they cannot become an empty
                # census or disappear into a generic UI-service timeout.
                for source in ("ns_ui.done", "ns_ui.A.json"):
                    if (dump_dir / source).is_file():
                        shutil.copy2(dump_dir / source,
                                     artifacts / f"{pending['artifact_stem']}-{source}.invalid")
                runner.verify()
                pending.update(status="REPLY_REFUSED", error=str(exc))
                raise CensusUnmeasured(f"malformed process census reply: {exc}") from exc
            runner.verify()
            if reply is None:
                return
            done, data = reply
        else:
            try:
                done = json.loads((dump_dir / "ns_ui.done").read_text())
                data = json.loads((dump_dir / "ns_ui.A.json").read_text())
            except (OSError, ValueError):
                return
        # A matching sentinel with an old payload is not a fresh snapshot.
        if (not isinstance(done, dict) or not isinstance(data, dict) or
                done.get("nonce") != pending["nonce"] or
                data.get("nonce") != pending["nonce"]):
            return
        runner.verify()
        stem = str(pending["artifact_stem"])
        (artifacts / f"{stem}.json").write_text(json.dumps(data, indent=2) + "\n")
        (artifacts / f"{stem}.done.json").write_text(json.dumps(done) + "\n")
        pending.update(status="SERVICED", ticks=data.get("ticks"),
                       completed_elapsed_s=time.monotonic() - phase_started)
        serviced = pending
        nonce = str(pending["nonce"])
        pending = None
        pending_query = None
        capture(f"reply-{len(requests):02d}")
        if census_accept is not None:
            try:
                accepted = census_accept(Census.parse(data, nonce))
            except CensusUnmeasured as exc:
                serviced.update(validation="REFUSED", error=str(exc))
                raise
            serviced["validation"] = "ACCEPTED" if accepted else "COMPLETE_WAITING"
            if accepted:
                elapsed = time.monotonic() - started
                outcome = "PROCESS_CENSUS_ACCEPTED"
        save()

    try:
        while time.monotonic() < deadline:
            if not runner.is_running():
                outcome = "GUEST_EXITED"
                break
            runner.verify()
            poll_reply()
            if elapsed is not None:
                break
            log = runner.log_text()
            lines = log.splitlines()
            # Concurrent file reads can end inside a printed APP line. Keep
            # that line behind the cursor until its newline arrives.
            if log and not log.endswith("\n"):
                lines = lines[:-1]
            for line in lines[app_cursor:]:
                event = observe.parse_app(line)
                if event is None:
                    continue
                if not first_modal:
                    # CurApName names the current cooperative process. Neither
                    # a Finder context nor four non-Photoshop events proves that
                    # Photoshop exited; preserve them without scoring absence.
                    evidence["app_events_total"] += 1
                    evidence["finder_context_events"] += int(event.app == "Finder")
                    photoshop = "Adobe Photoshop" in event.app
                    evidence["photoshop_context_events"] += int(photoshop)
                    evidence["photoshop_modal_events"] += int(photoshop and event.modal)
                    if len(evidence["app_events"]) < VMON_LAUNCH_EVIDENCE_LIMIT:
                        evidence["app_events"].append({
                            "line": line, "observed_elapsed_s": time.monotonic() - phase_started})
                    else:
                        evidence["app_events_dropped"] += 1
                elif "Adobe Photoshop" in event.app and event.modal:
                    elapsed = time.monotonic() - started
                    evidence["app_witness"] = line
                    outcome = "APP_FIRST_MODAL_OBSERVED"
                    break
            app_cursor = len(lines)
            if elapsed is not None:
                break
            now = time.monotonic()
            if (now >= next_capture and
                    evidence.get("periodic_frames", 0) < VMON_LAUNCH_EVIDENCE_LIMIT):
                ordinal = int(evidence.get("periodic_frames", 0)) + 1
                capture(f"wait-{ordinal:02d}")
                evidence["periodic_frames"] = ordinal
                next_capture = time.monotonic() + VMON_LAUNCH_EVIDENCE_INTERVAL
                if (pending is None and not request_path.exists() and
                        time.monotonic() < deadline):
                    query = (uidump.ProcessCensusRequest(dump_dir)
                             if census_accept is not None else None)
                    nonce = query.nonce if query is not None else uuid.uuid4().hex
                    request = (query.request if query is not None else
                               {"nonce": nonce, "backends": ["A"], "screenshot": False})
                    stem = f"{prefix}-ui-{len(requests) + 1:02d}"
                    (artifacts / f"{stem}.request.json").write_text(json.dumps(request) + "\n")
                    if query is not None:
                        runner.verify()
                        try:
                            query.submit()
                        except OSError as exc:
                            raise CensusUnmeasured(f"census request publication refused: {exc}") from exc
                        runner.verify()
                    else:
                        temporary = dump_dir / f".ns_ui.req.{nonce}.tmp"
                        temporary.write_text(json.dumps(request))
                        runner.verify()
                        os.replace(temporary, request_path)
                    pending_query = query
                    pending = {"nonce": nonce, "artifact_stem": stem, "status": "PENDING",
                               "requested_elapsed_s": time.monotonic() - phase_started}
                    requests.append(pending)
                save()
            time.sleep(min(0.25, max(0.0, deadline - time.monotonic())))
        if elapsed is None and outcome == timed_out:
            # Preserve the actual terminal screen while VNC is still connected.
            runner.verify()
            poll_reply()
            capture("timeout" if first_modal else "final")
        elif census_accept is not None:
            runner.verify()
            capture("final")
        return elapsed
    except Exception as exc:
        outcome = "OBSERVATION_ABORTED"
        evidence["error"] = str(exc)
        if isinstance(exc, CensusUnmeasured):
            # Fail closed while retaining terminal pixels before teardown.
            runner.verify()
            capture("final")
        raise
    finally:
        if pending is not None:
            if pending.get("status") == "PENDING":
                pending["status"] = "UI_REQUEST_UNSERVICED"
            pending["observed_until_elapsed_s"] = time.monotonic() - phase_started
            # Remove only our unconsumed request before dialog servicing starts.
            # A consumed request may still finish; nonce checks isolate its reply.
            try:
                request = json.loads(request_path.read_text())
                if isinstance(request, dict) and request.get("nonce") == pending["nonce"]:
                    request_path.unlink()
            except (OSError, ValueError):
                pass
        evidence["outcome"] = outcome
        evidence["ui_service"] = (
            pending["status"] if pending is not None else
            "SERVICED" if requests else "NOT_REQUESTED")
        evidence["ended_elapsed_s"] = time.monotonic() - phase_started
        save()


def _collect_process_census(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                            evidence: dict, prefix: str, timeout: float,
                            accept) -> None:
    elapsed = _observe_vmon_app_phase(
        runner, vnc, artifacts, scenario._nlines(runner), timeout, time.monotonic(),
        evidence, first_modal=False, census_accept=accept, phase_prefix=prefix)
    if elapsed is None:
        raise CensusUnmeasured(f"{prefix}: complete process census unavailable within {timeout}s")


def _process_census_safety(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           evidence: dict) -> QuitWitness:
    witnesses = []

    def accept(census):
        witnesses.append(QuitWitness(census, PHOTOSHOP.app))
        return True

    evidence["live_trap_return"] = "UNMEASURED"
    _collect_process_census(runner, vnc, artifacts, evidence, "00-process-safety",
                            VMON_PROCESS_SAFETY_TIMEOUT, accept)
    # This marks only an actual returned safety request on this arm. Unit tests
    # exercise the transition with fake files and do not certify a guest run.
    evidence["live_trap_return"] = "COMPLETE_REPLY_OBSERVED"
    (artifacts / "00-process-safety-evidence.json").write_text(
        json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    return witnesses[0]


def _wait_vmon_first_modal(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           since: int, timeout: float, phase_started: float,
                           evidence: dict[str, object]) -> float | None:
    return _observe_vmon_app_phase(
        runner, vnc, artifacts, since, timeout, phase_started, evidence, first_modal=True)


def _dismiss_default_color_dialog(runner: SlotRunner, vnc: Vnc,
                                  artifacts: Path, since: int,
                                  on_first_modal=None,
                                  phase_started: float | None = None,
                                  vm_on: bool = False,
                                  launch_evidence: dict[str, object] | None = None
                                  ) -> dict[str, float | int]:
    if phase_started is None:
        phase_started = time.monotonic()
    # Exact per-instruction attribution can make this phase many times slower
    # than the product path. Keep the correctness gate strict by default while
    # allowing an explicitly diagnostic run to finish collecting its evidence.
    launch_timeout = float(os.environ.get(
        "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT", "75"))
    if vm_on:
        elapsed = _wait_vmon_first_modal(
            runner, vnc, artifacts, since, launch_timeout, phase_started,
            launch_evidence if launch_evidence is not None else {})
    else:
        elapsed = scenario._await_since(
            runner, since,
            lambda event: "Adobe Photoshop" in event.app and event.modal,
            launch_timeout, "Photoshop default-color dialog")
    if elapsed is None:
        if vm_on:
            raise RuntimeError(
                "Photoshop first-modal APP witness was not observed; "
                "see 02-first-modal-evidence.json for UI service and terminal pixels")
        raise RuntimeError("Photoshop did not reach its default-color dialog")
    first_modal_s = time.monotonic() - phase_started
    if on_first_modal is not None:
        on_first_modal(first_modal_s)
    flushes_before_first_modal = runner.log_text().count("JIT cache flush")
    actions = 0
    color_seen = False
    clipboard_warnings = 0
    last_action = 0.0

    deadline = time.monotonic() + PHOTOSHOP_DIALOG_CLEAR_TIMEOUT
    app_ready = object()

    flushes_before_ready = 0

    def ready_from_log():
        nonlocal flushes_before_ready
        log = runner.log_text()
        events = [event for event in (
            observe.parse_app(line) for line in log.splitlines()[since:]
        ) if event is not None]
        if events and "Adobe Photoshop" in events[-1].app and not events[-1].modal:
            flushes_before_ready = log.count("JIT cache flush")
            return True
        return False

    def read(*, timeout):
        runner.verify()
        if ready_from_log():
            runner.verify()
            return app_ready
        runner.verify()
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("launch-dialog deadline expired before read")
        try:
            snap = uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except (uidump.SnapshotUnavailable, TimeoutError):
            runner.verify()
            raise
        runner.verify()
        return snap

    def clear(snap):
        nonlocal actions, color_seen, clipboard_warnings, last_action
        if snap is app_ready:
            return time.monotonic() < deadline
        dialog = snap.front_dialog()
        if dialog is None:
            return None
        text = " ".join(item.text for item in dialog.items).lower()
        action = None
        if file_dialog.find_button(dialog, "No", require_actionable=False) is not None:
            action = "color-defaults"
            if not color_seen:
                _capture_state(vnc, runner.dump_dir, artifacts, "03-color-dialog")
                color_seen = True
        elif file_dialog.find_button(dialog, "Ignore Profile", require_actionable=False) is not None:
            action = "ignore-monitor-profile"
        elif ("could not import the clipboard" in text
              and "unexpected end-of-file" in text
              and file_dialog.find_button(dialog, "OK", require_actionable=False) is not None):
            action = "clipboard-eof"
            clipboard_warnings += 1
            _capture_state(vnc, runner.dump_dir, artifacts, "04-clipboard-warning")
        else:
            raise RuntimeError(
                f"unexpected Photoshop launch dialog {dialog.title!r}: "
                f"{[(item.type, item.text) for item in dialog.items]}")
        now = time.monotonic()
        if action is not None and now - last_action >= 0.75:
            if action == "ignore-monitor-profile":
                _capture_state(vnc, runner.dump_dir, artifacts, "02-monitor-profile-warning")
            # Every accepted launch dialog has the intended safe action as its
            # default item. Return avoids an authentic-pointer traverse and is
            # robust when one modal was stacked behind another.
            press = vnc._client.keyPress

            def dispatch():
                nonlocal last_action, actions
                # A diagnostic capture or key lookup can outlast the modal.
                # Check the latest APP and lease before the resolved wire call.
                if ready_from_log():
                    return True
                runner.verify()
                at = time.monotonic()
                if at < deadline:
                    press("enter")
                    last_action = at
                    actions += 1
                return False

            return runner.action(dispatch) and time.monotonic() < deadline
        return False

    try:
        waits.wait_for_snapshot(
            read, clear,
            step="photoshop_launch_dialogs",
            timeout=max(0.0, deadline - time.monotonic()), snapshot_timeout=5.0,
            poll=0.25,
            guards_pipeline=None,
            alive=getattr(runner, "is_running", None),
            artifacts_dir=artifacts,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
    except waits.GuestExitedError as exc:
        raise RuntimeError("emulator exited while dismissing Photoshop launch dialogs") from exc
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Photoshop did not complete its bounded launch-dialog sequence: {exc}") from exc

    ready_s = time.monotonic() - phase_started
    print(f"  [gate] Photoshop launch dialogs cleared: {ready_s:.1f}s", flush=True)
    return {
        "first_modal_s": first_modal_s,
        "dialogs_to_ready_s": ready_s - first_modal_s,
        "launch_dialog_actions": actions,
        "clipboard_warnings": clipboard_warnings,
        "flushes_before_first_modal": flushes_before_first_modal,
        "flushes_before_ready": flushes_before_ready,
    }


def _observe_vmon_quit(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                       evidence: dict[str, object],
                       process_witness: QuitWitness | None = None) -> float:
    """Submit one quit and retain evidence; no UI-only process-exit verdict.

    W16's screenshot showed Photoshop while the adjacent UIDUMP described an
    inactive Finder context. A current-process APP event or disappearance from
    that context's WindowList cannot establish termination. Until a complete
    process-lifetime witness is accepted, this diagnostic must stop before shutdown.
    """
    runner.verify()
    pre_started = time.monotonic()
    vnc.capture(str(artifacts / "05-quit-before.png"))
    quit_bound = (VMON_PROCESS_POST_QUIT_TIMEOUT if process_witness is not None
                  else VMON_QUIT_OBSERVATION_TIMEOUT)
    evidence.update({
        "pre_frame": {"path": "05-quit-before.png", "requested_monotonic_s": pre_started,
                      "completed_monotonic_s": time.monotonic()},
        "bound_s": quit_bound,
        "process_exit": "UNMEASURED",
        "shutdown": "NOT_ATTEMPTED",
    })
    if process_witness is not None:
        def accept_pre(census):
            process_witness.before_quit(census)
            return True

        _collect_process_census(
            runner, vnc, artifacts, evidence.setdefault("pre_census", {}),
            "05-process-pre", VMON_PROCESS_PRE_QUIT_TIMEOUT, accept_pre)
    since = scenario._nlines(runner)
    runner.verify()
    started = time.monotonic()
    action = {"key": "super-q", "submitted_monotonic_s": started,
              "submitted_epoch_s": time.time(), "status": "SUBMITTING",
              "guest_consumption": "UNMEASURED"}
    evidence["action"] = action
    path = artifacts / "05-quit-evidence.json"
    path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    # One transport action only. Missing idle/UI replies must not queue repeated
    # Cmd-Q or Return events behind a guest that is still processing the first.
    try:
        vnc.key("super-q")
    except Exception as exc:
        action.update(status="SUBMISSION_FAILED", error=str(exc))
        raise
    else:
        action.update(status="TRANSPORT_RETURNED", returned_monotonic_s=time.monotonic())
    finally:
        path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    elapsed = _observe_vmon_app_phase(
        runner, vnc, artifacts, since, quit_bound, started,
        evidence, first_modal=False,
        census_accept=process_witness.after_quit if process_witness is not None else None)
    if process_witness is not None and elapsed is not None:
        evidence.update(process_exit="WITNESSED_ABSENT_TWICE",
                        shutdown="ELIGIBLE_SEPARATE_GATE",
                        post_quit_absent_censuses=process_witness.absent)
        path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
        return time.monotonic() - started
    if process_witness is not None:
        raise CensusUnmeasured(
            "UNMEASURED: two complete advancing post-Quit censuses unavailable; "
            "see 05-quit-evidence.json; shutdown not attempted")
    if evidence["outcome"] == "GUEST_EXITED":
        raise RuntimeError("emulator exited during VM-on Photoshop Quit observation")
    raise QuitCompletionUnmeasured(
        "UNMEASURED: Photoshop Quit completion lacks an authenticated process-exit witness; "
        "see 05-quit-evidence.json; shutdown not attempted")


def _quit_photoshop(runner: SlotRunner, vnc: Vnc, *, vm_on: bool = False,
                    artifacts: Path | None = None,
                    evidence: dict[str, object] | None = None,
                    process_witness: QuitWitness | None = None,
                    driver: UiDriver | None = None) -> float:
    if vm_on:
        if artifacts is None:
            raise ValueError("VM-on Quit observation requires an artifact directory")
        return _observe_vmon_quit(runner, vnc, artifacts,
                                  evidence if evidence is not None else {}, process_witness)
    started = time.monotonic()
    since = scenario._nlines(runner)
    if driver is not None:
        timeout = 35.0
        # Pass app_name=None because Finder folder windows ("Adobe Photoshop 7")
        # remain open behind Photoshop; finder._finder_quit_settled would reject
        # an open folder window whose title matches app_name (#3557).
        try:
            with uidump.foreground_snapshots():
                finder_mod.quit_to_finder(
                    driver,
                    session=runner,
                    vnc=vnc,
                    app_name=None,
                    avoid_titles=("Unsharp Mask", "Progress", "New"),
                    save_policy="discard",
                    settle_frames=3,
                    timeout=timeout,
                    reissue_after=2.0,
                    max_reissues=12,
                    guards_pipeline=_non_modal_guard_pipeline(),
                    clock=time.monotonic,
                    sleep=time.sleep,
                    qualified=True,
                )
        except finder_mod.FinderQuitError as exc:
            raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc
        except waits.GuestExitedError as exc:
            raise RuntimeError("emulator exited while quitting Photoshop") from exc
        tail_lines = runner.log_text().splitlines()[since:]
        app_events = [
            ev for ln in tail_lines if (ev := observe.parse_app(ln)) is not None
        ]
        if app_events and "Adobe Photoshop" in app_events[-1].app:
            remaining = timeout - max(0.0, time.monotonic() - started)
            if remaining <= 0:
                raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q")
            try:
                waits.wait_for_app_event(
                    runner.log_text,
                    lambda ev: "Adobe Photoshop" not in ev.app,
                    cursor=since + len(tail_lines),
                    step="photoshop_quit_app_event",
                    timeout=remaining,
                    guards_pipeline=_non_modal_guard_pipeline(),
                    session=runner,
                    alive=getattr(runner, "is_running", None),
                    artifacts_dir=artifacts,
                    capture_bundle_on_failure=artifacts is not None,
                    clock=time.monotonic,
                    sleep=time.sleep,
                )
            except waits.GuestExitedError as exc:
                raise RuntimeError("emulator exited while quitting Photoshop") from exc
            except waits.WaitTimeoutError as exc:
                raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc
        elapsed = time.monotonic() - started
        print(f"  [gate] Photoshop settled away to Finder: {elapsed:.1f}s", flush=True)
        return elapsed

    next_quit = started
    next_confirm = started

    def _quit_poll() -> tuple[float] | None:
        nonlocal next_quit, next_confirm
        now = time.monotonic()
        events = [event for event in (
            observe.parse_app(line) for line in runner.log_text().splitlines()[since:]
        ) if event is not None]
        recent = events[-4:]
        if (len(recent) == 4
                and not any("Adobe Photoshop" in event.app for event in recent)
                and any(event.app == "Finder" for event in recent)):
            elapsed = time.monotonic() - started
            print(f"  [gate] Photoshop settled away to Finder: {elapsed:.1f}s", flush=True)
            # Wrap in a 1-tuple so elapsed == 0.0 remains truthy to waits.wait_until.
            return (elapsed,)
        # Cmd-Q can expose a Photoshop-owned save/confirm chain. Reissuing
        # Cmd-Q while that modal owns input cannot advance the quit. Answer the
        # default action first, matching the shared workload quit primitive;
        # the benchmark always operates on a disposable disk clone.
        photoshop_modal = any(
            "Adobe Photoshop" in event.app and event.modal for event in recent)
        if photoshop_modal and now >= next_confirm:
            vnc.key("enter")
            next_confirm = now + 2.0
            next_quit = max(next_quit, now + 1.0)
        elif not photoshop_modal and now >= next_quit:
            vnc.key("super-q")
            next_quit = now + 2.0
        return None

    try:
        elapsed, = waits.wait_until(
            _quit_poll,
            step="photoshop_quit_to_finder",
            timeout=35.0,
            poll=0.2,
            guards_pipeline=None,
            alive=getattr(runner, "is_running", None),
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        return elapsed
    except waits.GuestExitedError as exc:
        raise RuntimeError("emulator exited while quitting Photoshop") from exc
    except waits.WaitTimeoutError as exc:
        raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc


def _relaunch_to_first_ui(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                          ledger: bool, existing_client=None) -> dict[str, object]:
    """Measure a same-boot warm launch to its first non-modal Photoshop UI."""
    client = None
    profile_active = False
    evidence: dict[str, object] = {}
    since = scenario._nlines(runner)
    # Select first so Finder input wakes the emulation thread and the scored
    # interval begins at the actual Open command, not filename typing.
    vnc.type_text(PHOTOSHOP.app, delay=0.06)
    time.sleep(uidump.FINDER_SELECT_SETTLE)
    if ledger:
        if existing_client is None:
            client, start_stats = _start_profile(
                runner, on_wait=lambda: vnc.key("shift"))
        else:
            client = existing_client
            start_stats = phase_profile.request_and_wait(
                client, phase_profile.PROFILE_START, "active",
                on_wait=lambda: vnc.key("shift"))
        profile_active = True
        evidence["start_generation"] = start_stats.get("cache_generation", "")
    phase_started = time.monotonic()
    vnc.key("super-o")
    try:
        waits.wait_for_app_event(
            runner.log_text,
            lambda event: "Adobe Photoshop" in event.app and not event.modal,
            cursor=since,
            step="photoshop_relaunch_ui",
            timeout=75.0,
            poll=0.2,
            guards_pipeline=_non_modal_guard_pipeline(),
            session=runner,
            alive=getattr(runner, "is_running", None),
            artifacts_dir=artifacts,
            capture_bundle_on_failure=True,
            clock=time.monotonic,
            sleep=time.sleep,
        )
    except waits.WaitTimeoutError as exc:
        raise RuntimeError("Photoshop same-boot relaunch did not reach non-modal UI") from exc
    evidence["first_ui_s"] = time.monotonic() - phase_started
    if profile_active and client is not None:
        stop_stats = phase_profile.request_and_wait(
            client, phase_profile.PROFILE_STOP, "frozen")
        frozen = json.loads(phase_profile.read_frozen_profile(client))
        (artifacts / "jit-phase-relaunch.json").write_text(
            json.dumps(frozen, indent=2, sort_keys=True) + "\n")
        evidence.update({
            "stop_generation": stop_stats.get("cache_generation", ""),
            "generation_stable": frozen.get("generationStable", False),
            "semantic_boundary": "same-boot-first-nonmodal-ui",
        })
    _capture_state(vnc, runner.dump_dir, artifacts, "06-relaunch-live")
    relaunch_driver = _make_driver(runner, vnc, artifacts)
    evidence["quit_s"] = _quit_photoshop(runner, vnc, artifacts=artifacts, driver=relaunch_driver)
    _capture_state(vnc, runner.dump_dir, artifacts, "07-relaunch-quit")
    return evidence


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
        for frac in _canvas_quadrant_white_fractions(image, box)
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
    started = time.monotonic()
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
            quadrants = _canvas_quadrant_white_fractions(image, box)
            last_max_white = max(quadrants)
            painted = all(frac < max_quadrant_white for frac in quadrants)
            crop_bytes = image.convert("RGB").crop(box).tobytes()
        if painted and prev_crop_bytes is not None and crop_bytes == prev_crop_bytes:
            snap = uidump.snapshot(runner.dump_dir, timeout=5.0)
            (artifacts / f"{stem}.json").write_text(
                json.dumps(snap.raw, indent=2) + "\n")
            (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
            return {
                "samples": samples,
                "settle_s": time.monotonic() - started,
                "quadrant_white_max": last_max_white,
            }
        # Only a painted frame can anchor stability; two identical unpainted
        # white frames must never count as settled.
        prev_crop_bytes = crop_bytes if painted else None
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RuntimeError(
                f"{stem} canvas did not finish painting and settle within "
                f"{timeout:g}s (last max_quadrant_white={last_max_white:.3f}, "
                f"samples={samples})")
        time.sleep(min(poll_interval, remaining))


def _exercise_document(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                       binary: Path | None = None, *,
                       private_tiff: dict[str, object] | None = None) -> float | dict[str, object]:
    """Create, paint, and discard one document to cover more than app startup."""
    started = time.monotonic()
    filter_fixture = os.environ.get("NS_E2E_PHOTOSHOP_FILTER") == "1"
    if filter_fixture:
        if not FILTER_FIXTURE_HOST.is_file():
            raise RuntimeError(f"Photoshop filter fixture is absent: {FILTER_FIXTURE_HOST}")
        # Photoshop may update metadata on a shared TIFF even when the document
        # is discarded. Bind the result to the freshly generated input before
        # the guest is allowed to open it.
        fixture_sha256 = file_sha256(FILTER_FIXTURE_HOST)
        if private_tiff is not None and fixture_sha256 != private_tiff.get("fixture_sha256"):
            raise RuntimeError("private TIFF bytes changed between generation and document open")
        with Image.open(FILTER_FIXTURE_HOST) as fixture_image:
            if fixture_image.size != (4096, 4096):
                raise RuntimeError(
                    f"unexpected Photoshop filter fixture size: {fixture_image.size}")
        if private_tiff is not None:
            private_tiff["decoded_rgb_before"] = _decoded_tiff_rgb(FILTER_FIXTURE_HOST)
    driver = _make_driver(runner, vnc, artifacts) if private_tiff is None else None
    if os.environ.get("NS_E2E_PHOTOSHOP_OPEN_INSPECT") == "1" or filter_fixture:
        if scenario._drive_until(
                runner, vnc, "super-o",
                lambda event: "Adobe Photoshop" in event.app and event.title == "Open",
                "Photoshop Open dialog", timeout=25.0, resend=2.0) is None:
            raise RuntimeError("Photoshop did not open its Open dialog")
        _capture_state(vnc, runner.dump_dir, artifacts, "05-open-dialog")
        # Photoshop 7 uses a Navigation Services Open dialog where uidump observes
        # a Control Strip Extension overlay instead of Dialog Manager items; drive
        # Desktop/path selection with VNC typing on both public and private routes.
        vnc.key("super-d")
        time.sleep(2.0)
        _capture_state(vnc, runner.dump_dir, artifacts, "05-open-desktop")
        if filter_fixture:
            for component in _private_tiff_walk(private_tiff):
                vnc.type_text(component, delay=0.06)
                time.sleep(2.0)
                vnc.key("enter")
                time.sleep(2.0)
            try:
                if private_tiff is not None:
                    document_snapshot = _wait_private_photoshop_window(
                        runner, artifacts, title_contains=FILTER_FIXTURE_HOST.stem,
                        window_class="document", timeout=30.0, evidence_stem="05-document-wait",
                        baseline_vnc=vnc, baseline_record=private_tiff.setdefault("render_evidence", {}))
                else:
                    assert driver is not None
                    document_snapshot = driver.wait_for_window(
                        title_contains=FILTER_FIXTURE_HOST.stem,
                        window_class="document",
                        timeout=90.0,
                        guards_pipeline=_non_modal_guard_pipeline(),
                    )
            except (waits.WaitTimeoutError, TimeoutError) as exc:
                raise RuntimeError("Photoshop did not open the filter fixture") from exc
            source_settle: dict[str, object] | None = None
            if private_tiff is not None:
                _witness_private_tiff_document(private_tiff, document_snapshot, artifacts)
            if private_tiff is None:
                source_settle = _capture_settled_filter_canvas(
                    runner, vnc, artifacts, "06-filter-source")
            vnc.open_menu_and_capture(285, str(artifacts / "07-filter-menu.png"))
            vnc.open_submenu_and_capture(
                285, 305, 215, str(artifacts / "08-sharpen-menu.png"))
            if os.environ.get("NS_E2E_PHOTOSHOP_FILTER_INSPECT") == "1":
                vnc.key("super-w")
                if private_tiff is None:
                    assert driver is not None
                    driver.wait_for(
                        lambda s: not s.find(title_contains=FILTER_FIXTURE_HOST.stem, visible=True),
                        step="photoshop_filter_inspect_close",
                        timeout=10.0,
                        poll=0.25,
                        guards_pipeline=_non_modal_guard_pipeline(),
                        capture_bundle_on_failure=True,
                    )
                else:
                    time.sleep(2.0)
                return time.monotonic() - started
            if private_tiff is None:
                assert driver is not None
                try:
                    menus.select_submenu(
                        driver,
                        "Filter",
                        "Sharpen",
                        "Unsharp Mask...",
                        settle=1.5,
                        enforce_guards=False,
                    )
                except (menus.MenuSelectionError, AssertionError, ValueError):
                    # Fall back to the calibrated VNC submenu coordinates if
                    # Photoshop's menu telemetry omits the submenu geometry.
                    vnc.submenu_select(285, 305, 215, 520, 264, settle=1.5)
                vnc.capture(str(artifacts / "08-after-unsharp-select.png"))
                try:
                    unsharp_snapshot = driver.wait_for_window(
                        title_contains="Unsharp Mask",
                        timeout=20.0,
                        guards_pipeline=_non_modal_guard_pipeline(),
                    )
                except (waits.WaitTimeoutError, TimeoutError) as exc:
                    raise RuntimeError("Photoshop did not open Unsharp Mask") from exc
            else:
                vnc.submenu_select(285, 305, 215, 520, 264, settle=1.5)
                time.sleep(2.0)
                vnc.capture(str(artifacts / "08-after-unsharp-select.png"))
                try:
                    unsharp_snapshot = _wait_private_photoshop_window(
                        runner, artifacts, title_contains="Unsharp Mask",
                        window_class=None, timeout=20.0, evidence_stem="08-unsharp-wait")
                except TimeoutError as exc:
                    raise RuntimeError("Photoshop did not open Unsharp Mask") from exc
            _capture_state(vnc, runner.dump_dir, artifacts, "08-unsharp-dialog")
            filter_settings = _configure_unsharp_settings(
                vnc, unsharp_snapshot, artifacts, runner=runner)
            filter_contention_start = _host_contention_snapshot(
                {runner._emulator_pid()})
            filter_profile_enabled = _filter_profile_requested()
            filter_profile_client = None
            filter_profile_result: dict[str, object] | None = None
            filter_profile_active = False
            if filter_profile_enabled:
                filter_profile_client, start_stats = _start_profile(runner)
                filter_profile_active = True
                filter_profile_result = {
                    "start_generation": start_stats.get("cache_generation", ""),
                    "start_epoch": start_stats["profile_applied_epoch"],
                    "semantic_boundary": "unsharp-progress-complete",
                }
            filter_sample_seconds = int(os.environ.get(
                "NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS", "0"))
            filter_sample: phase_profile.HostSample | None = None
            filter_sample_result: dict[str, object] | None = None
            if filter_sample_seconds:
                if binary is None:
                    raise RuntimeError(
                        "filter host sampling lacks validated emulator provenance")
                pid = runner._emulator_pid()
                process_command = phase_profile.validate_emulator_pid(pid, binary)
                filter_sample = phase_profile.HostSample.start(
                    pid, filter_sample_seconds, artifacts / "host-filter-sample.txt")
                filter_sample_result = {
                    "pid": pid,
                    "process_command": process_command,
                    "command": filter_sample.command,
                    "started_monotonic": filter_sample.started_monotonic,
                }
            if private_tiff is not None:
                filter_timeout = float(os.environ.get("NS_E2E_PHOTOSHOP_FILTER_TIMEOUT", "60"))
            filter_started = time.monotonic()
            # Private completion owns one deadline from Enter, including input
            # latency. The legacy route retains its existing timer boundary.
            if private_tiff is not None:
                deadline = filter_started + filter_timeout
            vnc.key("enter")
            if private_tiff is None:
                filter_timeout = float(os.environ.get("NS_E2E_PHOTOSHOP_FILTER_TIMEOUT", "60"))
                deadline = time.monotonic() + filter_timeout
            progress_seen = False
            absent_since: float | None = None
            try:
                if private_tiff is not None:
                    private_completion = _wait_private_filter_complete(runner, artifacts, deadline)
                else:
                    def _filter_settled(snap: uidump.Snapshot) -> bool:
                        nonlocal progress_seen, absent_since
                        unsharp_visible = bool(
                            snap.find(title_contains="Unsharp Mask", visible=True))
                        progress_visible = bool(snap.find(title="Progress", visible=True))
                        progress_seen = progress_seen or progress_visible
                        if not unsharp_visible and not progress_visible:
                            if progress_seen:
                                return True
                            if absent_since is None:
                                absent_since = time.monotonic()
                            elif time.monotonic() - absent_since >= 2.0:
                                return True
                        else:
                            absent_since = None
                        return False

                    assert driver is not None
                    try:
                        driver.wait_for(
                            _filter_settled,
                            step="photoshop_unsharp_mask_complete",
                            timeout=max(0.1, deadline - time.monotonic()),
                            poll=0.25,
                            snapshot_timeout=5.0,
                            guards_pipeline=_non_modal_guard_pipeline(),
                            capture_bundle_on_failure=True,
                        )
                    except guards.GuardTrippedError as exc:
                        raise RuntimeError(str(exc)) from exc
                    except waits.GuestExitedError as exc:
                        raise RuntimeError(
                            "emulator exited while Unsharp Mask was running") from exc
                    except (waits.WaitTimeoutError, TimeoutError) as exc:
                        # A synchronous Photoshop filter can monopolize the guest
                        # UI task longer than the introspection RPC timeout. That
                        # is evidence that work is still in flight until the
                        # overall deadline, as long as the slot wrapper remains alive.
                        if not runner.is_running():
                            raise RuntimeError(
                                "emulator exited while Unsharp Mask was running") from exc
                        raise RuntimeError(
                            f"Unsharp Mask did not complete within {filter_timeout:g}s") from exc
            except BaseException:
                if filter_sample is not None:
                    filter_sample.terminate()
                if filter_profile_active and filter_profile_client is not None:
                    try:
                        phase_profile.request_and_wait(
                            filter_profile_client, phase_profile.PROFILE_STOP, "frozen")
                    except Exception:
                        pass
                if filter_profile_client is not None:
                    filter_profile_client.close()
                raise
            filter_boundary = time.monotonic()
            if filter_sample is not None:
                filter_sample.request_boundary_stop()
            if filter_profile_active and filter_profile_client is not None:
                stop_stats = phase_profile.request_and_wait(
                    filter_profile_client, phase_profile.PROFILE_STOP, "frozen")
                filter_profile_active = False
                frozen = json.loads(
                    phase_profile.read_frozen_profile(filter_profile_client))
                (artifacts / "jit-filter-phase-profile.json").write_text(
                    json.dumps(frozen, indent=2, sort_keys=True) + "\n")
                assert filter_profile_result is not None
                filter_profile_result.update({
                    "stop_generation": stop_stats.get("cache_generation", ""),
                    "stop_epoch": stop_stats["profile_applied_epoch"],
                    "generation_stable": frozen.get("generationStable", False),
                    "elapsed_s": frozen.get("elapsedSeconds", 0.0),
                    "unique_blocks": frozen.get("uniqueBlocks", 0),
                    "total_entries": frozen.get("total", 0),
                })
                filter_profile_client.close()
                filter_profile_client = None
            filter_s = filter_boundary - filter_started
            if filter_sample is not None and filter_sample_result is not None:
                filter_sample.finish_boundary_stop()
                filter_sample_result["ended_monotonic"] = filter_sample.ended_monotonic
                filter_sample_result["semantic_boundary"] = "unsharp-progress-complete"
            filter_contention_end = _host_contention_snapshot(
                {runner._emulator_pid()})
            # Dialog dismissal precedes the final QuickDraw repaint. Keep the
            # scored boundary above, but validate only after the framebuffer
            # has converged to the completed document.
            pixel_evidence = None
            result_settle: dict[str, object] | None = None
            if private_tiff is not None:
                time.sleep(5.0)
                try:
                    runner.action(lambda: vnc.capture(str(artifacts / "09-filter-result.png")))
                except TimeoutError as exc:
                    raise ReadinessUnmeasured("private filter result framebuffer request completion unknown") from exc
                (artifacts / "09-filter-result.json").write_text(json.dumps(private_completion.raw, indent=2) + "\n")
                pixel_evidence = _private_filter_pixel_evidence(
                    artifacts / "06-filter-source.png", artifacts / "09-filter-result.png")
                pixel_evidence["context_scope"] = "qualified completion snapshot precedes repaint delay and capture; not joined-frame authority"
            else:
                result_settle = _capture_settled_filter_canvas(
                    runner, vnc, artifacts, "09-filter-result")
                with (
                    Image.open(artifacts / "06-filter-source.png") as before_image,
                    Image.open(artifacts / "09-filter-result.png") as after_image,
                ):
                    before = before_image.convert("RGB").crop(FILTER_CANVAS_BOX)
                    after = after_image.convert("RGB").crop(FILTER_CANVAS_BOX)
                    diff = ImageChops.difference(before, after)
                    stat = ImageStat.Stat(diff)
                    rms = (sum(value * value for value in stat.rms) / 3.0) ** 0.5
                    changed = sum(
                        1 for pixel in diff.get_flattened_data()
                        if any(channel for channel in pixel))
                    changed_fraction = changed / (diff.width * diff.height)
                if rms < 0.25 or changed_fraction < 0.001:
                    raise RuntimeError(
                        "Unsharp Mask completed without a qualified visible pixel change")
            if private_tiff is not None:
                vnc.key("super-w")
                time.sleep(1.0)
                close_deadline = time.monotonic() + 20.0
                _discard_private_filter_document(runner, vnc, artifacts, close_deadline)
            else:
                assert driver is not None
                driver.key("super-w")
                close_snap = driver.wait_for(
                    lambda snap: (
                        snap.front_dialog() is not None
                        or not snap.find(title_contains="NewSheep Filter Bench", visible=True)
                    ),
                    step="photoshop_filter_document_close_or_prompt",
                    timeout=20.0,
                    poll=0.25,
                    snapshot_timeout=5.0,
                    guards_pipeline=_non_modal_guard_pipeline(),
                    capture_bundle_on_failure=True,
                )
                dialog = close_snap.front_dialog()
                if dialog is not None:
                    discard = file_dialog.find_button(
                        dialog, "Don't Save", "No", require_actionable=False,
                    )
                    if discard is None:
                        raise RuntimeError("filter document close lacked discard action")
                    vnc.held_click(*discard.rect.center)
                    driver.wait_for(
                        lambda s: (
                            s.front_dialog() is None
                            and not s.find(title_contains="NewSheep Filter Bench", visible=True)
                        ),
                        step="photoshop_filter_discard_dismissed",
                        timeout=15.0,
                        poll=0.25,
                        guards_pipeline=_non_modal_guard_pipeline(),
                        capture_bundle_on_failure=True,
                    )
            workload_result: dict[str, object] = {
                "fixture": "NewSheep Filter Bench.tif",
                "fixture_sha256": fixture_sha256,
                "fixture_dimensions": [4096, 4096],
                "filter": "Unsharp Mask (explicit benchmark settings)",
                "settings": filter_settings,
                "filter_s": filter_s,
                "total_use_s": time.monotonic() - started,
                "host_contention": {
                    "activity_start": filter_contention_start,
                    "activity_end": filter_contention_end,
                },
            }
            if private_tiff is not None:
                workload_result["pixel_evidence"] = pixel_evidence
                workload_result["endpoints"] = {
                    "settings": {"status": "STRICT_SAME_FRAME_SETTINGS_OBSERVED",
                                 "evidence": "08-unsharp-settings-sampling.json"},
                    "filter_dialog_completion": {"status": "QUALIFIED_COMPLETION_OBSERVED",
                                 "evidence": "09-filter-completion.json", "filter_mathematics": "UNMEASURED"},
                    "discard": {"status": "QUALIFIED_FIXTURE_ABSENCE_OBSERVED",
                                 "evidence": "10-filter-discard.json"}}
            else:
                workload_result.update(
                    pixel_rms=rms,
                    changed_fraction=changed_fraction,
                    source_settle=source_settle,
                    result_settle=result_settle,
                )
            if filter_sample_result is not None:
                workload_result["host_sample"] = filter_sample_result
            if filter_profile_result is not None:
                workload_result["jit_phase_profile"] = filter_profile_result
            return workload_result
        vnc.key("esc")
        if driver is not None:
            driver.wait_for(
                lambda s: s.front_dialog() is None,
                step="photoshop_open_inspect_dismiss",
                timeout=10.0,
                poll=0.25,
                guards_pipeline=_non_modal_guard_pipeline(),
                capture_bundle_on_failure=True,
            )
        else:
            time.sleep(2.0)
    if driver is None:
        driver = _make_driver(runner, vnc, artifacts)
    if scenario._drive_until(
            runner, vnc, "super-n",
            lambda event: "Adobe Photoshop" in event.app and event.title == "New",
            "Photoshop New document dialog", timeout=25.0, resend=2.0) is None:
        raise RuntimeError("Photoshop did not open its New document dialog")
    # Photoshop implements this as a custom document-class window rather than
    # a Dialog Manager dialog. UIDUMP can prove the window identity/bounds but
    # cannot enumerate its controls. The OK button occupies the top-right of
    # this Photoshop 7 window; address it relative to the observed bounds.
    snap = driver.wait_for_window(
        title="New",
        timeout=15.0,
        guards_pipeline=_non_modal_guard_pipeline(),
    )
    matches = snap.find(title="New", visible=True)
    new_window = matches[0] if matches else None
    if new_window is None:
        raise RuntimeError("Photoshop logged the New window but UIDUMP found no visible window")
    _capture_state(vnc, runner.dump_dir, artifacts, "05-new-document-dialog")
    bounds = new_window.content_bounds
    if bounds.right - bounds.left < 200 or bounds.bottom - bounds.top < 100:
        raise RuntimeError(f"unexpected Photoshop New window bounds: {bounds}")
    vnc.key("enter")
    created_started = time.monotonic()
    try:
        snap = driver.wait_for_window(
            title_contains="Untitled-",
            timeout=10.0,
            guards_pipeline=_non_modal_guard_pipeline(),
        )
        print(f"  [gate] Photoshop default document via Return: "
              f"{time.monotonic() - created_started:.1f}s", flush=True)
    except (waits.WaitTimeoutError, TimeoutError):
        print("  [gate] Photoshop default document via Return: TIMEOUT after 10s",
              flush=True)
        vnc.held_click(bounds.right - 49, bounds.top + 20)
        created_started = time.monotonic()
        try:
            snap = driver.wait_for_window(
                title_contains="Untitled-",
                timeout=15.0,
                guards_pipeline=_non_modal_guard_pipeline(),
            )
            print(f"  [gate] Photoshop default document via held click: "
                  f"{time.monotonic() - created_started:.1f}s", flush=True)
        except (waits.WaitTimeoutError, TimeoutError) as exc:
            raise RuntimeError("Photoshop did not create the default document") from exc
    documents = snap.find(title_contains="Untitled-", visible=True)
    document = documents[0] if documents else None
    new_still_visible = snap.find(title="New", visible=True)
    if (document is None or document.window_class != "document"
            or new_still_visible
            or document.content_bounds.right - document.content_bounds.left < 200
            or document.content_bounds.bottom - document.content_bounds.top < 150):
        raise RuntimeError(
            "UIDUMP did not prove a substantial Untitled document replacing New")
    # Reset foreground/background colors, then fill with the foreground color.
    # This is a real pixel mutation and exercises display/document paths without
    # relying on version-specific menu coordinates.
    vnc.key("d")
    # vncdotool names the classic Mac Backspace key "delete".
    vnc.key("alt-delete")
    fill_bounds = document.content_bounds
    if fill_bounds.right > fill_bounds.left and fill_bounds.bottom > fill_bounds.top:
        driver.wait_for_region_settle(
            (fill_bounds.left, fill_bounds.top, fill_bounds.right, fill_bounds.bottom),
            consecutive=2,
            step="photoshop_fill_document_settle",
            timeout=10.0,
            poll=0.25,
            guards_pipeline=_non_modal_guard_pipeline(),
        )
    _capture_state(vnc, runner.dump_dir, artifacts, "06-filled-document")

    # Photoshop's custom window list can transiently publish the document with
    # an empty title even while the immediately preceding independent snapshot
    # and screenshot show Untitled-1. Reuse the bounds from the gated creation
    # snapshot instead of turning that observer quirk into a false app failure.
    title = document.struct_bounds
    next_close = 0.0
    dialog = None
    closed_cleanly = False

    def _close_prompt_or_gone(snap: uidump.Snapshot) -> bool:
        nonlocal next_close, dialog, closed_cleanly
        dlg = snap.front_dialog()
        if dlg is not None:
            dialog = dlg
            return True
        # Require at least one super-w attempt (next_close > 0.0) so a
        # transient empty-title snapshot on poll 1 does not fake a clean close.
        if next_close > 0.0 and not snap.find(title_contains="Untitled-1", visible=True):
            closed_cleanly = True
            return True
        now = time.monotonic()
        if now >= next_close:
            # Diagnostic interpreter windows can make Photoshop miss one input
            # poll. Re-activate the already gated document and resend the
            # idempotent close command on a bounded cadence.
            vnc.held_click(
                title.left + min(100, (title.right - title.left) // 2),
                title.top + 10,
                settle=0.25,
                hold=0.12,
            )
            vnc.key("super-w")
            next_close = now + 2.0
        return False

    try:
        driver.wait_for(
            _close_prompt_or_gone,
            step="photoshop_close_untitled_document",
            timeout=20.0,
            poll=0.25,
            snapshot_timeout=5.0,
            guards_pipeline=_non_modal_guard_pipeline(),
            capture_bundle_on_failure=True,
        )
    except waits.WaitTimeoutError:
        dialog = None
    if closed_cleanly:
        # A close without a prompt is valid only if Photoshop did not mark
        # the fill dirty. The disposable clone still prevents persistence.
        return time.monotonic() - started
    if dialog is None:
        raise RuntimeError("Photoshop did not close or ask whether to save the changed document")
    _capture_state(vnc, runner.dump_dir, artifacts, "07-discard-dialog")
    discard = file_dialog.find_button(dialog, "Don't Save", "No", require_actionable=False)
    if discard is None:
        raise RuntimeError(
            "Photoshop discard dialog lacked a Don't Save/No button: "
            f"{[(item.type, item.text) for item in dialog.items]}")
    vnc.held_click(*discard.rect.center)
    driver.wait_for(
        lambda s: (
            s.front_dialog() is None
            and not s.find(title_contains="Untitled-1", visible=True)
        ),
        step="photoshop_untitled_discard_dismissed",
        timeout=15.0,
        poll=0.25,
        guards_pipeline=_non_modal_guard_pipeline(),
        capture_bundle_on_failure=True,
    )
    return time.monotonic() - started


def _expected_failure_outcome(verdict: object) -> str:
    """Name how a verdict relates to the registered prediction (shared rule, #2058)."""
    return expected_failure.outcome(verdict)


def _write_result(artifacts: Path, result: dict[str, object]) -> None:
    """Write result.json, stamping the expected-failure outcome from the verdict.

    The stamp is derived from ``verdict`` at write time and never feeds back
    into it.
    """
    expected = result.get("expected_failure")
    if isinstance(expected, dict):
        expected["outcome"] = _expected_failure_outcome(result.get("verdict"))
    (artifacts / "result.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n")


def _expected_failure_banner(expected: dict[str, object], *, when: str,
                             verdict: object = None, code: int | None = None) -> str:
    """Return the loud, grep-able expected-failure banner for one run edge."""
    return expected_failure.banner(
        expected, target="make e2e-newworld-photoshop-vmoff (Photoshop 7.0.1 first launch)",
        when=when, verdict=verdict, code=code)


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


def _native_unmeasured(artifacts: Path, mode: str, reason: str) -> int:
    """The native arm could not be set up: UNMEASURED with the remedy, never PASS."""
    artifacts.mkdir(parents=True, exist_ok=True)
    _write_result(artifacts, {"schema_version": 1, "verdict": "UNMEASURED",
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
                                 "witness": native_nvram.witness(log, native.mode)}
    result["native_nvram"] = record
    witness = record["witness"]
    assert isinstance(witness, dict)
    if not witness["ok"]:
        raise native_nvram.Unavailable(str(witness["reason"]))
    if native.mode == "on":
        store = native_nvram.store_witness(native)
        record["store"] = store
        if not store["ok"]:
            if store["readable"]:
                raise RuntimeError(f"native NVRAM: {store['reason']}")
            raise native_nvram.Unavailable(str(store["reason"]))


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
        shared_vmoff = shared_slot and not (vmon or coherent_vmon)
        slot_override = run.get("slot_override")
        env_slot = os.environ.get("NS_E2E_SLOT")
        slot = (int(slot_override) if slot_override is not None
                else int(env_slot) if env_slot is not None
                else (None if shared_vmoff else 3))
        runner = SlotRunner(
            media, dump_dir, slot,
            profile=(VMON_PROFILE if vmon else
                     COHERENT_VMON_PROFILE if coherent_vmon else PROFILE),
            timeout=(VMON_SLOT_TIMEOUT if vmon else
                     COHERENT_VMON_SLOT_TIMEOUT if coherent_vmon else 360),
            slot_exclusive=not (vmon or coherent_vmon or shared_vmoff),
            **({"functional_admission": True} if shared_vmoff else {}),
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
        port = runner.vnc_port()
        if port <= 0 or not wait_for_port(port):
            raise RuntimeError("emulator did not expose VNC during boot")
        vnc = Vnc(port=port)
        if shared_vmoff:
            vnc = runner.guarded_client(vnc)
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
