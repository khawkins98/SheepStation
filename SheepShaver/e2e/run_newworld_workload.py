#!/usr/bin/env python3
"""NewWorld 9.2.2 real-application launch/activity/quit feasibility runner."""

from __future__ import annotations

from contextlib import ExitStack
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable

from sse2e import (
    bench_export,
    drive,
    fast_path,
    finder as finder_mod,
    guards,
    imagecmp,
    journey,
    observe,
    phase_profile,
    scenario,
    session,
    uidump,
    vm_policy,
    waits,
)
from sse2e.vnc import Vnc
from sse2e.driver import UiDriver
from sse2e.journey import (
    ACTIVE_EMULATOR_CPU_PCT,
    DEFAULT_APPS,
    DEFAULT_BOOT_922,
    JourneyContext,
    JourneyResult,
    JourneyRunner,
    JourneySpec,
    JourneyStep,
    MAX_LOAD_PER_LOGICAL_CPU,
    SUMMARY_METRICS,
    Workload,
    ab_schedule,
)
from sse2e.session import (
    APM_TOOL,
    EMULATOR,
    LifecycleLeaseError,
    SHEEPSHAVER,
    SlotRunner,
    classify_lease_refusal,
    file_sha256,
    format_slot_outcome,
    git_revision,
    validate_launch_provenance,
    wait_for_port,
)


HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
SAFE_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")

# #1863: bound on seeing an opened Finder folder/volume window come to the front.
# 10 s matches run_photoshop_smoke._wait_for_finder_front for the same observable.
FINDER_OPEN_TIMEOUT_S = 10.0

WORKLOADS = {
    "classilla-smoke": Workload(
        name="classilla-smoke",
        folders=("Classilla 9.3.4b",),
        app="Classilla",
        app_signal="Classilla",
        activity=((8.0, "noop"),),
        settle_seconds=8.0,
    ),
    "pinball-smoke": Workload(
        name="pinball-smoke",
        folders=("3D Pinball Demo",),
        app="3D Pinball Demo",
        app_signal="Pinball",
        # Enter starts/advances the demo, Down launches the ball, then fixed
        # flipper/nudge input supplies a bounded authentic activity interval.
        activity=((2.0, "enter"), (2.0, "down"), (2.0, "ctrl"),
                  (1.0, "shift"), (2.0, "space"), (3.0, "ctrl"),
                  (1.0, "shift")),
        settle_seconds=4.0,
    ),
}


# ---------------------------------------------------------------------------
# Backwards-compatible helper shims (also exposed from sse2e.journey)
# ---------------------------------------------------------------------------


def _workload_identity(workload: Workload, boot_sha: str, apps_sha: str) -> tuple[str, dict]:
    return journey.workload_identity(workload, boot_sha, apps_sha, profile=PROFILE)


def workload_vm_pin(*, measured: bool) -> str | None:
    """Match the treatment scheduled by SlotRunner for the v02.28 E2E profile."""
    treatment = session.treatment_from_environment()
    if treatment and treatment[0] == "NS_M18_GUEST_VM_OFF":
        return treatment[1]
    if measured or treatment or os.environ.get(session.REQUIRE_HEARTBEAT_QUIET_ENV) == "1":
        return "1"
    return None


def qualify_workload_vm(log: str, *, pin: str | None,
                        disk_asks_for_vm: bool | None) -> dict:
    # Only an explicitly unset experiment arm requires default provenance.
    # An ordinary functional run admits either consistent policy.
    unset = pin == session.UNSET_TREATMENT_VALUE
    expect = None
    if pin and not unset:
        expect = vm_policy.GUEST_CONTROLLED if pin.startswith("0") else vm_policy.HYBRID
    failures = vm_policy.policy_failures(log, expect=expect, disk_asks_for_vm=disk_asks_for_vm)
    evidence = vm_policy.read(log)
    if unset and not evidence.by_default:
        failures.append("unset VM treatment expected a default decision")
    elif pin and not unset:
        # ns_guest_vm_decide limits the source value to 16 bytes.
        printed = os.fsencode(pin)[:16].decode("utf-8", errors="replace")
        source = f"NS_M18_GUEST_VM_OFF={printed}"
        if evidence.policy_source != source:
            failures.append(f"expected source={source}, got {evidence.policy_source}")
    if failures:
        raise RuntimeError("VM policy qualification failed: " + "; ".join(failures))
    return evidence.to_dict()


def _profile_summary(profile: dict) -> dict[str, object]:
    return journey.profile_summary(profile)


def _build_media(output: Path, apps: Path) -> Path:
    boot_env = os.environ.get("NS_E2E_NEWWORLD_BOOT", "")
    boot_disk = Path(boot_env) if boot_env else DEFAULT_BOOT_922
    return journey.build_workload_media(
        output,
        apps,
        boot_disk=boot_disk,
        apm_tool=APM_TOOL,
        cwd=SHEEPSHAVER.parent,
    )


def _artifact_dir(name: str) -> Path:
    requested = os.environ.get("NS_E2E_WORKLOAD_ARTIFACT_DIR", "")
    if requested:
        path = Path(requested).resolve()
        root = (HERE / "artifacts").resolve()
        if path == root or root not in path.parents:
            raise RuntimeError(f"workload artifact path escaped {root}: {path}")
    else:
        path = HERE / "artifacts" / f"newworld-{name}-{time.strftime('%Y%m%d-%H%M%S')}"
    if path.exists():
        raise RuntimeError(f"workload artifact directory already exists: {path}")
    path.mkdir(parents=True)
    return path


def _validate_provenance(runner: SlotRunner) -> tuple[Path, dict[str, str], dict[str, str]]:
    return journey.validate_provenance(runner)


def _validated_asset_sha(path: Path, expected_env: str) -> str:
    return journey.validated_asset_sha(path, expected_env)


def _capture_state(vnc: Vnc, dump_dir: Path, artifacts: Path, stem: str,
                   runner: SlotRunner | None = None) -> uidump.Snapshot | None:
    return journey.capture_state(vnc, dump_dir, artifacts, stem, runner=runner)


def _open_selected(vnc: Vnc, name: str, delay: float = 2.0, *,
                   cursor: Callable[[], int] | None = None) -> int | None:
    vnc.type_text(name, delay=0.06)
    # PRIM type-to-select settle before Cmd-O (READINESS-WAITS.md §3).
    time.sleep(0.5)
    since = cursor() if cursor else None
    vnc.key("super-o")
    if delay > 0:
        time.sleep(delay)
    return since


def _await_finder_front(runner: SlotRunner, dump_dir: Path, title: str,
                        timeout: float = FINDER_OPEN_TIMEOUT_S) -> dict[str, object]:
    """Wait, boundedly, until UIDUMP reports ``title`` as the front window."""
    started = time.monotonic()
    deadline = started + timeout
    attempts: list[dict[str, object]] = []
    evidence: dict[str, object] = {"title": title, "timeout_s": timeout, "attempts": attempts}

    def observe(*, timeout: float) -> uidump.Snapshot:
        record: dict[str, object] = {}

        def read() -> uidump.Snapshot | TimeoutError | uidump.SnapshotUnavailable:
            # A slow lease check consumes the same title deadline as the transport.
            request = min(timeout, max(0.0, deadline - time.monotonic()))
            record["request_timeout_s"] = round(request, 3)
            if request == 0:
                return TimeoutError("Finder title deadline expired before request")
            try:
                return uidump.snapshot(dump_dir, timeout=request)
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                # Carry a refusal through the post-read lease check before retrying.
                return exc

        snap = runner.action(read)
        attempts.append(record)
        record["t_s"] = round(time.monotonic() - started, 3)
        if isinstance(snap, (TimeoutError, uidump.SnapshotUnavailable)):
            refused = isinstance(snap, uidump.SnapshotUnavailable)
            record.update(outcome="refused" if refused else "no-reply", detail=str(snap))
            if refused:
                time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
            raise snap
        front = snap.front_window()
        record.update(nonce=getattr(snap, "nonce", ""), front=None if front is None else front.title,
                      outcome="late")
        return snap

    def matches(_snap: uidump.Snapshot) -> bool:
        if time.monotonic() >= deadline:
            return False
        record = attempts[-1]
        if record["front"] == title:
            record["outcome"] = "front"
            return True
        record["outcome"] = "not-front"
        time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
        return False

    try:
        waits.wait_for_snapshot(
            observe, matches, step=f"Finder front window {title!r}",
            timeout=max(0.0, deadline - time.monotonic()), snapshot_timeout=5.0,
            poll=0.0, clock=time.monotonic, sleep=time.sleep, capture_bundle_on_failure=False)
    except waits.WaitTimeoutError as exc:
        evidence.update(outcome="timeout", elapsed_s=round(time.monotonic() - started, 3),
                        reason=str(exc))
    else:
        evidence.update(outcome="front", elapsed_s=attempts[-1]["t_s"])
    return evidence


def _open_finder_window(runner: SlotRunner, vnc: Vnc, dump_dir: Path, artifacts: Path,
                        name: str, navigation: list[dict[str, object]]) -> None:
    """Open ``name`` by type-to-select and wait for its front window."""
    ui = UiDriver(session=runner, vnc=vnc, dump_dir=dump_dir, artifacts_dir=artifacts,
                  snapshot_transport=session.FilePollSnapshotTransport(dump_dir),
                  clock=time.monotonic, sleep=time.sleep)
    parent = str(navigation[-1]["title"]) if navigation else "Desktop"
    finder_mod.dispatch_open(ui, name, parent_title=parent, select_settle=0.5, clear=False)
    evidence = _await_finder_front(runner, dump_dir, name)
    navigation.append(evidence)
    (artifacts / "finder-navigation.json").write_text(
        json.dumps(navigation, indent=2, sort_keys=True) + "\n")
    if evidence["outcome"] != "front":
        raise RuntimeError(
            f"Finder did not bring {name!r} to the front within "
            f"{evidence['timeout_s']:.0f}s ({len(evidence['attempts'])} observations): {evidence['reason']}")


def _wait_for_pinball_window(runner: SlotRunner, vnc: Vnc, dump_dir: Path) -> None:
    """Dismiss Pinball's legacy Sierra-folder modal and wait for the game window."""
    deadline = time.monotonic() + 30.0

    def observe(*, timeout: float) -> uidump.Snapshot:
        def read() -> uidump.Snapshot | TimeoutError | uidump.SnapshotUnavailable:
            # Lease admission can consume part of the poll's remaining budget.
            remaining = min(timeout, deadline - time.monotonic())
            if remaining <= 0:
                raise TimeoutError("Pinball launch observation deadline expired")
            try:
                return uidump.snapshot(dump_dir, timeout=remaining)
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                # Return the observation through action so its post-read lease
                # check runs even on the last refused request before expiry.
                return exc

        observation = runner.action(read)
        if isinstance(observation, (TimeoutError, uidump.SnapshotUnavailable)):
            print(f"Pinball launch observation unavailable: {observation}", flush=True)
            if isinstance(observation, uidump.SnapshotUnavailable):
                time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
            raise observation
        return observation

    def reached_game(snap: uidump.Snapshot) -> bool:
        if time.monotonic() >= deadline:
            return False
        if snap.find(title="Ultra Pinball", visible=True):
            return True
        dialog = snap.front_dialog()
        if dialog is not None:
            ok = uidump.find_item(dialog, text="OK", type="button")
            vnc.key("enter")
            time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
            if time.monotonic() >= deadline:
                return False
            vnc.held_click(*ok.rect.center)
        time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
        return False

    try:
        # The predicate owns the existing modal settle delays. The shared wait
        # keeps refusal evidence across silent polls and checks the deadline
        # before dispatching any input based on a snapshot.
        waits.wait_for_snapshot(
            observe, reached_game, step="Pinball game window",
            timeout=max(0.0, deadline - time.monotonic()), snapshot_timeout=5.0,
            poll=0.0, clock=time.monotonic, sleep=time.sleep, capture_bundle_on_failure=False)
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Pinball did not reach its Ultra Pinball game window: {exc}") from exc


def _legacy_launch(runner: SlotRunner, vnc: Vnc, dump_dir: Path, artifacts: Path,
                   workload: Workload) -> float:
    ui = UiDriver(session=runner, vnc=vnc, dump_dir=dump_dir, artifacts_dir=artifacts,
                  snapshot_transport=session.FilePollSnapshotTransport(dump_dir),
                  clock=time.monotonic, sleep=time.sleep)
    finder_mod.close_to_desktop(ui)
    navigation: list[dict[str, object]] = []
    _open_finder_window(runner, vnc, dump_dir, artifacts, "E2E Apps", navigation)
    _capture_state(vnc, dump_dir, artifacts, "01-apps-volume", runner)
    for folder in workload.folders:
        _open_finder_window(runner, vnc, dump_dir, artifacts, folder, navigation)
    final = _capture_state(vnc, dump_dir, artifacts, "02-app-folder", runner)
    if final is None or not finder_mod.front_window_matches(final, title=str(navigation[-1]["title"])):
        raise RuntimeError("Finder lost the launch folder before the audio workload")
    # Keep the scored launch interval free of further snapshot traffic.
    started = time.monotonic()
    since = _open_selected(vnc, workload.app, delay=0.2, cursor=lambda: scenario._nlines(runner))
    elapsed = scenario._await_since(
        runner, since,
        lambda event: workload.app_signal.lower() in event.app.lower(),
        75.0, "application launch")
    if elapsed is None:
        _capture_state(vnc, dump_dir, artifacts, "03-launch-failed", runner)
        raise RuntimeError(f"{workload.app!r} did not become the front application")
    if workload.name == "pinball-smoke":
        _wait_for_pinball_window(runner, vnc, dump_dir)
    launch_seconds = time.monotonic() - started
    # Explicit post-launch settle (READINESS-WAITS.md): let app splash/init settle before profiling.
    time.sleep(workload.settle_seconds)
    _capture_state(vnc, dump_dir, artifacts, "03-launched", runner)
    return launch_seconds


_launch = _legacy_launch


def _start_profile(runner: SlotRunner, on_wait=None) -> tuple[object, dict[str, str]]:
    return journey.start_profile(runner, on_wait=on_wait)


def _activity(vnc: Vnc, workload: Workload) -> float:
    started = time.monotonic()
    for delay, key in workload.activity:
        # DUR measured activity schedule (READINESS-WAITS.md §3).
        time.sleep(delay)
        if key != "noop":
            vnc.key(key)
    return time.monotonic() - started


def _legacy_quit(runner: SlotRunner, vnc: Vnc, workload: Workload) -> float:
    started = time.monotonic()
    driver = UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=session.FilePollSnapshotTransport(runner.dump_dir),
        dump_dir=runner.dump_dir,
    )
    _quit_via_finder(driver, runner, vnc, workload)
    return time.monotonic() - started


_quit = _legacy_quit


# ---------------------------------------------------------------------------
# Layer-4 typed Python journeys (pinball-smoke & classilla-smoke)
# ---------------------------------------------------------------------------


def _await_pinball_game_window(ctx: JourneyContext) -> None:
    """Wait via ``UiDriver`` for Pinball's game window, clearing its expected Sierra modal."""
    non_modal = guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )

    def _ready_or_dismiss(snap: uidump.Snapshot) -> bool:
        if snap.find(title="Ultra Pinball", visible=True):
            return True
        dialog = snap.front_dialog()
        if dialog is not None:
            ok = uidump.find_item(dialog, text="OK", type="button")
            # Preserve the known Sierra-folder dialog's authentic input paths.
            ctx.driver.key("enter")
            ctx.sleep(0.5)
            ctx.vnc.held_click(*ok.rect.center)
        return False

    # JourneyRunner publishes str(exc) and the attached bundle. Let the shared
    # wait carry both refusal and final transport evidence to that boundary.
    ctx.driver.wait_for(
        _ready_or_dismiss,
        step="pinball_game_window",
        timeout=30.0,
        poll=0.5,
        snapshot_timeout=5.0,
        guards_pipeline=non_modal,
    )


def _launch_via_journey(ctx: JourneyContext, workload: Workload) -> float:
    """Navigate Finder, launch ``workload.app``, wait on ``[APP]``, and settle."""
    finder_mod.close_to_desktop(ctx.driver)
    finder_mod.open_path(
        ctx.driver,
        ("E2E Apps",),
        close_to_desktop_first=False,
        timeout=FINDER_OPEN_TIMEOUT_S,
    )
    ctx.capture("01-apps-volume")
    parent = "E2E Apps"
    for folder in workload.folders:
        finder_mod.open_folder(
            ctx.driver,
            folder,
            parent_title=parent,
            timeout=FINDER_OPEN_TIMEOUT_S,
        )
        parent = folder
    ctx.capture("02-app-folder")
    if not finder_mod.front_window_matches(ctx.driver.snapshot(), title=parent):
        raise RuntimeError(f"Finder lost the launch folder {parent!r}")
    # Typing is part of the launch time. Only move the log cursor to dispatch.
    started = ctx.clock()
    ctx.driver.type_text(workload.app, delay=0.06)
    # PRIM type-to-select settle before Cmd-O (READINESS-WAITS.md §3).
    ctx.sleep(0.5)
    since = ctx.log_cursor()
    ctx.driver.key("super-o")
    launch_guards = guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )
    guard_ctx_factory = (
        ctx.driver._guard_ctx_factory("application_launch")
        if ctx.driver is not None and callable(getattr(ctx.driver, "_guard_ctx_factory", None))
        else None
    )
    capture_bundle = (
        ctx.driver.capture_bundle_on_failure if ctx.driver is not None else True
    )
    try:
        waits.wait_for_app_event(
            ctx.log_text,
            lambda event: workload.app_signal.lower() in event.app.lower(),
            cursor=since,
            step="application_launch",
            timeout=75.0,
            guards_pipeline=launch_guards,
            guard_ctx_factory=guard_ctx_factory,
            session=ctx.session,
            artifacts_dir=ctx.artifacts_dir,
            capture_bundle_on_failure=capture_bundle,
            clock=ctx.clock,
            sleep=ctx.sleep,
        )
    except waits.WaitTimeoutError as exc:
        ctx.capture("03-launch-failed")
        err = RuntimeError(f"{workload.app!r} did not become the front application")
        if exc.bundle is not None:
            err.bundle = exc.bundle  # type: ignore[attr-defined]
        raise err from exc

    if workload.name == "pinball-smoke":
        _await_pinball_game_window(ctx)
    launch_seconds = ctx.clock() - started
    # Explicit post-launch settle (READINESS-WAITS.md): let app splash/init reach steady state
    # before JIT phase profiling starts.
    if workload.settle_seconds > 0:
        ctx.sleep(workload.settle_seconds)
    ctx.capture("03-launched")
    return launch_seconds


def _quit_via_finder(
    driver: UiDriver,
    runner: Any,
    vnc: Any,
    workload: Workload,
    *,
    clock=time.monotonic,
    sleep=time.sleep,
) -> None:
    """Quit ``workload.app`` and converge on settled Finder via ``sse2e.finder``."""
    started = clock()
    timeout = 30.0
    issued = False

    def _send_quit(_target=None) -> None:
        nonlocal issued
        if not issued and workload.name == "pinball-smoke":
            # Gameplay owns the keyboard until Esc returns Pinball to its pause/menu state.
            driver.key("esc")
            sleep(1.0)
        issued = True
        driver.key("super-q")

    log_fn = (
        runner.log_text
        if runner is not None and callable(getattr(runner, "log_text", None))
        else getattr(driver, "_read_log", None)
    )
    since_line = len((log_fn() or "").splitlines()) if callable(log_fn) else 0
    avoid = ("Ultra Pinball",) if workload.name == "pinball-smoke" else ()
    # Pass app_name=None here because _launch_via_journey / _legacy_launch leaves
    # "E2E Apps" and workload.folders (e.g. "3D Pinball Demo", "Classilla 9.3.4b")
    # open in Finder with role=None; finder._finder_quit_settled rejects any
    # visible non-Desktop window whose title contains app_name, which would reject
    # Finder's own open folder windows and spin to FinderQuitError. Finder
    # ownership, Special menu, non-modal state, avoid_titles, and 3-frame settle
    # remain enforced, and [APP] log corroboration is checked below.
    try:
        with uidump.foreground_snapshots():
            finder_mod.quit_to_finder(
                driver,
                session=runner,
                vnc=vnc,
                app_name=None,
                avoid_titles=avoid,
                quit_action=_send_quit,
                save_policy="discard",
                settle_frames=3,
                timeout=timeout,
                reissue_after=3.0,
                max_reissues=8,
                clock=clock,
                sleep=sleep,
                qualified=True,
            )
    except finder_mod.FinderQuitError as exc:
        raise RuntimeError(f"{workload.app!r} did not return to Finder after Cmd-Q") from exc

    if callable(log_fn):
        tail_lines = (log_fn() or "").splitlines()[since_line:]
        app_events = [
            ev for ln in tail_lines if (ev := observe.parse_app(ln)) is not None
        ]
        base_app = workload.app_signal.casefold()
        if app_events and base_app in app_events[-1].app.casefold():
            remaining = timeout - max(0.0, clock() - started)
            if remaining <= 0:
                raise RuntimeError(
                    f"{workload.app!r} did not return to Finder after Cmd-Q"
                )
            quit_guards = guards.GuardPipeline(
                [
                    guards.DSErrGuard(),
                    guards.DiskRepairGuard(),
                    guards.SoftwareUpdateGuard(),
                ]
            )
            guard_ctx_factory = (
                driver._guard_ctx_factory("finder_quit_app_event")
                if callable(getattr(driver, "_guard_ctx_factory", None))
                else None
            )
            try:
                waits.wait_for_app_event(
                    lambda: log_fn() or "",
                    lambda ev: base_app not in ev.app.casefold(),
                    cursor=since_line + len(tail_lines),
                    step="finder_quit_app_event",
                    timeout=remaining,
                    guards_pipeline=quit_guards,
                    guard_ctx_factory=guard_ctx_factory,
                    session=runner,
                    artifacts_dir=getattr(driver, "artifacts_dir", None),
                    capture_bundle_on_failure=getattr(
                        driver, "capture_bundle_on_failure", True
                    ),
                    clock=clock,
                    sleep=sleep,
                )
            except waits.WaitTimeoutError as exc:
                raise RuntimeError(
                    f"{workload.app!r} did not return to Finder after Cmd-Q"
                ) from exc


def _session_emulator_pid(sess: Any) -> int:
    """Resolve the emulator PID from either ``SlotRunner`` or ``GuestSession``."""
    pid_fn = getattr(sess, "_emulator_pid", None)
    if callable(pid_fn):
        return int(pid_fn())
    identity = getattr(sess, "lease_identity", None)
    if identity is not None and getattr(identity, "emulator_pid", None) is not None:
        return int(identity.emulator_pid)
    raise RuntimeError("session does not expose an emulator PID")


def build_workload_journey(workload: Workload) -> JourneySpec:
    """Build the typed Layer-4 ``JourneySpec`` for ``pinball-smoke`` or ``classilla-smoke``."""

    def step_launch(ctx: JourneyContext) -> float:
        timings = ctx.state.setdefault("timings", {})
        if _launch is not _legacy_launch:
            launch_s = _launch(ctx.session, ctx.vnc, ctx.dump_dir, ctx.artifacts_dir, workload)
        else:
            launch_s = _launch_via_journey(ctx, workload)
        timings["launch_s"] = launch_s
        return launch_s

    def step_start_profile(ctx: JourneyContext) -> None:
        timings = ctx.state.setdefault("timings", {})
        provenance = ctx.state.setdefault("provenance", {})
        try:
            client, start_stats = _start_profile(ctx.session)
            ctx.state["client"] = client
            ctx.state["profile_active"] = True
            timings["profile_start_generation"] = start_stats.get("cache_generation", "")
            binary, metadata, launch = _validate_provenance(ctx.session)
            provenance.update(
                {
                    "binary": str(binary),
                    "experiment": metadata,
                    "launch": launch,
                    "workload_identity": ctx.state.get("workload_identity", ""),
                    "workload_manifest": ctx.state.get("workload_manifest", {}),
                }
            )
            pid = _session_emulator_pid(ctx.session)
            provenance["host_contention"] = {
                "activity_start": _host_contention_snapshot({pid}),
            }
            sample_seconds = int(os.environ.get("NS_E2E_HOST_SAMPLE_SECONDS", "0"))
            if sample_seconds:
                process_command = phase_profile.validate_emulator_pid(pid, binary)
                host_sample = phase_profile.HostSample.start(
                    pid, sample_seconds, ctx.artifacts_dir / "host-sample.txt"
                )
                ctx.state["host_sample"] = host_sample
                provenance["host_sample"] = {
                    "pid": pid,
                    "process_command": process_command,
                    "command": host_sample.command,
                    "started_monotonic": host_sample.started_monotonic,
                }
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            ctx.state["profile_error"] = f"profile start inconclusive: {exc}"

    def step_activity(ctx: JourneyContext) -> float:
        timings = ctx.state.setdefault("timings", {})
        started = ctx.clock()
        for delay, key in workload.activity:
            # DUR measured activity interval (READINESS-WAITS.md §3).
            ctx.sleep(delay)
            if key != "noop":
                ctx.driver.key(key)
        activity_s = ctx.clock() - started
        timings["activity_s"] = activity_s
        ctx.capture("04-activity")
        if ctx.artifacts_dir is not None:
            activity_image = ctx.artifacts_dir / "04-activity.png"
            if activity_image.is_file():
                timings["activity_phash"] = str(imagecmp.phash_masked(activity_image, masks=()))
        return activity_s

    def step_stop_profile(ctx: JourneyContext) -> None:
        if not ctx.state.get("profile_active") or ctx.state.get("client") is None:
            return
        client = ctx.state["client"]
        host_sample = ctx.state.get("host_sample")
        timings = ctx.state.setdefault("timings", {})
        provenance = ctx.state.setdefault("provenance", {})
        try:
            contention_record = provenance.get("host_contention")
            if isinstance(contention_record, dict):
                contention_record["activity_end"] = _host_contention_snapshot(
                    {_session_emulator_pid(ctx.session)}
                )
            if host_sample is not None:
                if host_sample.process.poll() is None:
                    raise RuntimeError("host sample did not finish within the activity interval")
                host_sample.finish(timeout=0.5)
                sample_record = provenance.get("host_sample")
                if isinstance(sample_record, dict):
                    sample_record["ended_monotonic"] = host_sample.ended_monotonic
            stop_stats = phase_profile.request_and_wait(
                client, phase_profile.PROFILE_STOP, "frozen"
            )
            ctx.state["profile_active"] = False
            timings["profile_stop_generation"] = stop_stats.get("cache_generation", "")
            frozen = json.loads(phase_profile.read_frozen_profile(client))
            if ctx.artifacts_dir is not None:
                (ctx.artifacts_dir / "jit-phase-profile.json").write_text(
                    json.dumps(frozen, indent=2, sort_keys=True) + "\n"
                )
            if timings["profile_start_generation"] != timings["profile_stop_generation"]:
                ctx.state["profile_error"] = "JIT cache generation changed during activity"
            elif not frozen.get("generationStable", False):
                ctx.state["profile_error"] = "frozen profile reports an unstable JIT cache generation"
            elif not (frozen.get("cpu") or {}).get("qualified", False):
                ctx.state["profile_error"] = "frozen CPU attribution overflowed or did not qualify"
            else:
                ctx.state["profile_summary"] = _profile_summary(frozen)
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            ctx.state["profile_error"] = f"profile stop inconclusive: {exc}"

    def step_quit(ctx: JourneyContext) -> float:
        timings = ctx.state.setdefault("timings", {})
        started = ctx.clock()
        if _quit is not _legacy_quit:
            quit_s = _quit(ctx.session, ctx.vnc, workload)
        else:
            _quit_via_finder(
                ctx.driver,
                ctx.session,
                ctx.vnc,
                workload,
                clock=ctx.clock,
                sleep=ctx.sleep,
            )
            quit_s = ctx.clock() - started
        timings["quit_s"] = quit_s
        ctx.capture("05-quit")
        return quit_s

    return JourneySpec(
        name=workload.name,
        profile=PROFILE,
        steps=(
            JourneyStep("launch", step_launch, description=f"Launch {workload.app}"),
            JourneyStep("start_profile", step_start_profile, description="Start JIT phase profile"),
            JourneyStep("activity", step_activity, description=f"Drive {workload.name} activity"),
            JourneyStep("stop_profile", step_stop_profile, description="Freeze JIT phase profile"),
            JourneyStep("quit", step_quit, description=f"Quit {workload.app} to Finder"),
        ),
    )


def _parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "workload",
        nargs="?",
        default="pinball-smoke",
        help="workload name (default: pinball-smoke)",
    )
    parser.add_argument(
        "--shared-slot",
        action="store_true",
        help="run functional verification under ns-boot-lock.sh shared without --exclusive (non-qualifying)",
    )
    return parser.parse_args(argv[1:])


def _single_run(argv: list[str]) -> int:
    args = _parse_args(argv)
    name = args.workload
    shared_slot = bool(args.shared_slot)
    workload = WORKLOADS.get(name)
    if workload is None:
        print(f"FAIL: unknown workload {name!r} (known: {', '.join(WORKLOADS)})")
        return 1
    apps = Path(os.environ.get("NS_E2E_APPSDISK", str(DEFAULT_APPS))).resolve()
    if not apps.is_file():
        print(f"FAIL: apps disk is absent: {apps}")
        return 1

    artifacts = _artifact_dir(name)
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    work = Path(tempfile.mkdtemp(prefix=f"ns-newworld-{name}-"))
    media = work / "newworld-workload.dsk"
    scored_log_files = ExitStack()
    runner: SlotRunner | None = None
    vnc: Vnc | None = None
    ctx: JourneyContext | None = None
    failure: dict[str, object] | None = None
    try:
        boot = _build_media(media, apps)
        boot_sha = _validated_asset_sha(boot, "NS_E2E_WORKLOAD_EXPECTED_BOOT_SHA256")
        apps_sha = _validated_asset_sha(apps, "NS_E2E_WORKLOAD_EXPECTED_APPS_SHA256")
        identity, manifest = _workload_identity(workload, boot_sha, apps_sha)
        print(f"derived media: boot={boot} apps={apps} output={media}", flush=True)
        slot_override = os.environ.get("NS_E2E_SLOT")
        if shared_slot:
            slot = int(slot_override) if slot_override is not None else None
            runner = SlotRunner(
                media,
                dump_dir,
                slot,
                profile=PROFILE,
                extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                slot_exclusive=False,
                functional_admission=True,
                measured=False,
            )
        else:
            slot = int(slot_override) if slot_override is not None else 3
            runner = SlotRunner(
                media,
                dump_dir,
                slot,
                profile=PROFILE,
                extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                measured=True,
            )
        # SlotRunner enables the generated-code phase observer from this flag.
        os.environ["NS_E2E_PHASE_PROFILE"] = "1"
        runner.scored_log_files = scored_log_files
        runner.start()
        boot_event = drive._await_boot_ready(runner, 120.0)
        if boot_event is None:
            raise RuntimeError("NewWorld 9.2.2 boot did not reach Finder")
        vnc = session.attach_slot_console(runner, wait_fn=wait_for_port, vnc_factory=Vnc)
        if boot_event.modal:
            _capture_state(vnc, dump_dir, artifacts, "00-boot-modal", runner)
            raise RuntimeError("NewWorld 9.2.2 reached Finder with an unexpected modal")
        if not drive._await_ready(runner, 60.0):
            raise RuntimeError("NewWorld 9.2.2 boot did not reach settled Finder")

        driver = UiDriver(
            session=runner,
            vnc=vnc,
            snapshot_transport=session.FilePollSnapshotTransport(dump_dir),
            dump_dir=dump_dir,
            artifacts_dir=artifacts,
            capture_bundle_on_failure=True,
        )
        ctx = JourneyContext(
            session=runner,
            driver=driver,
            artifacts_dir=artifacts,
            dump_dir=dump_dir,
            workload=workload,
            state={
                "timings": {},
                "profile_summary": {},
                "provenance": {},
                "profile_active": False,
                "profile_error": "",
                "client": None,
                "host_sample": None,
                "workload_identity": identity,
                "workload_manifest": manifest,
            },
        )
        jres: JourneyResult = JourneyRunner(capture_bundle_on_step_error=False).run(
            build_workload_journey(workload), ctx
        )
        if jres.lease_refusal is not None:
            record = jres.lease_refusal
            failure = record
            if record.get("verdict") == "FAIL":
                (artifacts / "guest-exit.json").write_text(json.dumps(record, indent=2) + "\n")
                print(f"FAIL: {name}: {record['reason']} "
                      f"({format_slot_outcome(record['slot_outcome'])})", flush=True)
                print(f"artifacts: {artifacts}")
                return 1
            (artifacts / "refusal.json").write_text(json.dumps(record, indent=2) + "\n")
            print(f"FATAL-HARNESS: {name}: lease refusal: {jres.reason}", flush=True)
            return 4
        if not jres.ok:
            if jres.verdict == "UNMEASURED":
                record = {
                    "verdict": "UNMEASURED",
                    "reason": jres.reason,
                    "failed_step": jres.failed_step,
                    "bundle_dir": str(jres.bundle_dir) if jres.bundle_dir else None,
                }
                failure = record
                (artifacts / "refusal.json").write_text(json.dumps(record, indent=2) + "\n")
                print(f"INCONCLUSIVE: {name}: {jres.reason}", flush=True)
                print(f"artifacts: {artifacts}")
                return 4
            raise RuntimeError(jres.reason or f"journey failed at step {jres.failed_step}")

        timings = ctx.state["timings"]
        profile_summary = ctx.state["profile_summary"]
        provenance = ctx.state["provenance"]
        profile_error = str(ctx.state.get("profile_error") or "")

        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        log = runner.read_scored_boot_log() if code == 0 else runner.log_text()
        clean = code == 0 and drive.clean_shutdown(code, log)
        timings["clean_shutdown"] = clean
        timings["profile_verdict"] = "INCONCLUSIVE" if profile_error else "CAPTURED"
        timings["profile_reason"] = profile_error
        if runner.run_dir is not None:
            runner.copy_artifacts(artifacts)
        if not clean or "BOOT-VERDICT: PASS" not in runner.wrapper_text():
            raise RuntimeError(f"lifecycle was not clean (exit={code})")
        if profile_error:
            raise RuntimeError(profile_error)
        # Revalidate after the complete lifecycle so a build/revision change
        # during a repeated calibration cannot be archived as comparable.
        _, final_metadata, _ = _validate_provenance(runner)
        if final_metadata != provenance.get("experiment"):
            raise RuntimeError("launch provenance changed during the workload lifecycle")
        result = {
            "schema_version": 2,
            "vm": qualify_workload_vm(log, pin=workload_vm_pin(measured=not shared_slot),
                                      disk_asks_for_vm=None),
            "workload": name,
            "timings": timings,
            "profile": profile_summary,
            "provenance": provenance,
            "bootLogReceipts": fast_path.receipts(
                log, runner=f"newworld-workload ({name})", best_effort_warning=True),
        }
        if shared_slot:
            result["shared_slot"] = True
            result["timing_qualified"] = False
            result["boot_admission"] = getattr(runner, "boot_admission", None)
        with runner.scored_publication(artifacts, result) as stage:
            (stage / "result.json").write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
        mode_note = " [non-qualifying/functional --shared-slot]" if shared_slot else ""
        print(f"PASS: {name}: launch={timings['launch_s']:.2f}s "
              f"activity={timings['activity_s']:.2f}s quit={timings['quit_s']:.2f}s; "
              f"profile={timings['profile_verdict']}{mode_note}")
        print(f"artifacts: {artifacts}")
        return 0
    except LifecycleLeaseError as exc:
        record = classify_lease_refusal(runner, exc)
        failure = record
        if record["verdict"] == "FAIL":
            if isinstance(exc, session.WorkloadShutdownFailed):
                # The classifier already authenticated the exit. A missing log
                # only qualifies the optional artifact, including on rollover.
                assert runner is not None
                runner.report_log(record, refresh=True)
                journey.write_result(artifacts, {"schema_version": 2, "workload": name, **record})
            (artifacts / "guest-exit.json").write_text(json.dumps(record, indent=2) + "\n")
            print(f"FAIL: {name}: {record['reason']} "
                  f"({format_slot_outcome(record['slot_outcome'])})", flush=True)
            print(f"artifacts: {artifacts}")
            return 1
        (artifacts / "refusal.json").write_text(json.dumps(record, indent=2) + "\n")
        print(f"FATAL-HARNESS: {name}: lease refusal: {exc}", flush=True)
        return 4
    except Exception as exc:
        failure = {"verdict": "FAIL", "reason": str(exc)}
        if runner is not None and runner.proc is not None \
                and runner.proc.poll() is None and vnc is not None:
            try:
                _capture_state(vnc, dump_dir, artifacts, "99-failed", runner)
            except Exception:
                pass
        print(f"FAIL: {name}: {exc}")
        print(f"artifacts: {artifacts}")
        return 1
    finally:
        host_sample = ctx.state.get("host_sample") if ctx is not None else None
        profile_active = bool(ctx.state.get("profile_active")) if ctx is not None else False
        client = ctx.state.get("client") if ctx is not None else None
        if host_sample is not None:
            host_sample.terminate()
        if profile_active and client is not None:
            try:
                phase_profile.request_and_wait(
                    client, phase_profile.PROFILE_STOP, "frozen", timeout=1.0)
            except Exception:
                pass
        if client is not None:
            client.close()
        if vnc is not None:
            vnc.close()
        if runner is not None:
            try:
                (artifacts / "emulator.log").write_text(runner.log_text())
            except Exception:
                pass
            runner.terminate()
            if failure is not None:
                receipts = fast_path.journey_receipts(runner, runner=f"newworld-workload ({name})")
                fast_path.publish_journey_receipts(
                    artifacts, {"schema_version": 2, "workload": name, **failure}, receipts)
        if runner is None or not runner.is_running():
            shutil.rmtree(work, ignore_errors=True)
        else:
            print(f"retained media for bounded wrapper cleanup: {work}", flush=True)
        scored_log_files.close()


def _hash_distance(left: str, right: str) -> int:
    return (int(left, 16) ^ int(right, 16)).bit_count()


def _parse_active_emulators(
        output: str, exclude_pids: set[int] | frozenset[int] = frozenset()
) -> list[dict[str, object]]:
    return journey.parse_active_emulators(output, exclude_pids)


def _host_contention_snapshot(exclude_pids: set[int] | frozenset[int] = frozenset()
                              ) -> dict[str, object]:
    return journey.host_contention_snapshot(exclude_pids)


def _format_summary(summary: dict, label: str) -> str:
    lines = [f"workload summary ({label}) — fixed-window throughput median ± CV:"]
    for metric in SUMMARY_METRICS:
        item = summary.get(metric)
        if item is None:
            continue
        flag = " <- noisy" if item["cv_pct"] >= 5.0 else ""
        lines.append(
            f"  {metric:<28} {item['median']:>14.3f} ±{item['cv_pct']:>6.2f}% "
            f"[{item['min']:.3f}..{item['max']:.3f}] n={item['n']}{flag}")
    return "\n".join(lines)


def _run_batch(argv: list[str], runs: int) -> int:
    args = _parse_args(argv)
    name = args.workload
    if args.shared_slot:
        print("FAIL: --shared-slot is functional-only and cannot qualify A/A or A/B batches")
        return 2
    workload = WORKLOADS.get(name)
    if workload is None:
        print(f"FAIL: unknown workload {name!r}")
        return 2
    ab = os.environ.get("NS_E2E_WORKLOAD_AB") == "1"
    if runs < 1:
        raise ValueError("workload batch requires at least one run")
    if runs < 2 and not ab:
        raise ValueError("workload calibration requires at least two runs")
    apps = Path(os.environ.get("NS_E2E_APPSDISK", str(DEFAULT_APPS))).resolve()
    boot = Path(os.environ.get("NS_E2E_NEWWORLD_BOOT", str(DEFAULT_BOOT_922))).resolve()
    if not apps.is_file() or not boot.is_file() or not EMULATOR.is_file():
        print("FAIL: workload assets or emulator binary are absent")
        return 2

    experiment_id = (os.environ.get("NS_E2E_EXPERIMENT_ID", "") or
                     f"{name}-{'ab' if ab else 'aa'}-{time.strftime('%Y%m%d-%H%M%S')}")
    if not SAFE_ID.fullmatch(experiment_id):
        print(f"FAIL: unsafe experiment id: {experiment_id!r}")
        return 2
    treatment_env = os.environ.get("NS_E2E_AB_ENV", "")
    values = {
        "A": os.environ.get("NS_E2E_AB_A", ""),
        "B": os.environ.get("NS_E2E_AB_B", ""),
    }
    if ab:
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", treatment_env):
            print(f"FAIL: invalid AB environment name: {treatment_env!r}")
            return 2
        if (not values["A"] or not values["B"] or values["A"] == values["B"] or
                any(char.isspace() for char in values["A"] + values["B"])):
            print("FAIL: AB values must be distinct, non-empty, and contain no whitespace")
            return 2

    sample_seconds = int(os.environ.get("NS_E2E_HOST_SAMPLE_SECONDS", "0"))
    activity_seconds = sum(delay for delay, _ in workload.activity)
    if sample_seconds < 0 or sample_seconds >= activity_seconds:
        print(f"FAIL: HOST_SAMPLE_SECONDS must be 0..{int(activity_seconds) - 1}")
        return 2

    expected_binary_sha = file_sha256(EMULATOR)
    expected_revision = git_revision()
    boot_sha = file_sha256(boot)
    apps_sha = file_sha256(apps)
    workload_identity, manifest = _workload_identity(workload, boot_sha, apps_sha)
    schedule = ab_schedule(runs) if ab else tuple("A" for _ in range(runs))
    batch = HERE / "artifacts" / f"newworld-{name}-{experiment_id}"
    if batch.exists():
        print(f"FAIL: experiment artifact directory already exists: {batch}")
        return 2
    batch.mkdir(parents=True)
    records: list[dict] = []
    rows_by_arm: dict[str, list[dict]] = {"A": [], "B": []}
    failure = ""

    for index, arm in enumerate(schedule, 1):
        if file_sha256(EMULATOR) != expected_binary_sha or git_revision() != expected_revision:
            failure = f"binary or revision changed before run {index}"
            break
        artifact_dir = batch / f"run-{index:02d}-{arm.lower()}"
        child_env = dict(
            os.environ,
            NS_E2E_WORKLOAD_RUNS="1",
            NS_E2E_WORKLOAD_AB="0",
            NS_E2E_WORKLOAD_ARTIFACT_DIR=str(artifact_dir),
            NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256=expected_binary_sha,
            NS_E2E_WORKLOAD_EXPECTED_GIT_REVISION=expected_revision,
            NS_E2E_WORKLOAD_EXPECTED_BOOT_SHA256=boot_sha,
            NS_E2E_WORKLOAD_EXPECTED_APPS_SHA256=apps_sha,
        )
        if ab:
            child_env.update({
                "NS_E2E_EXPERIMENT_ID": experiment_id,
                "NS_E2E_ARM": arm,
                "NS_E2E_TREATMENT_ENV": treatment_env,
                "NS_E2E_TREATMENT_VALUE": values[arm],
                "NS_E2E_EXPECTED_BINARY_SHA256": expected_binary_sha,
                "NS_E2E_EXPECTED_GIT_REVISION": expected_revision,
            })
        else:
            for key in ("NS_E2E_EXPERIMENT_ID", "NS_E2E_ARM", "NS_E2E_TREATMENT_ENV",
                        "NS_E2E_TREATMENT_VALUE", "NS_E2E_EXPECTED_BINARY_SHA256",
                        "NS_E2E_EXPECTED_GIT_REVISION"):
                child_env.pop(key, None)
        print(f"\n=== {name} {'A/B' if ab else 'A/A'} {index}/{len(schedule)} "
              f"arm={arm}{f' {treatment_env}={values[arm]}' if ab else ''} ===", flush=True)
        contention_before = _host_contention_snapshot()
        code = subprocess.run([sys.executable, str(Path(__file__).resolve()), name],
                              env=child_env).returncode
        contention_after = _host_contention_snapshot()
        result_path = artifact_dir / "result.json"
        result = json.loads(result_path.read_text()) if result_path.is_file() else None
        activity_contention = ((result or {}).get("provenance", {})
                               .get("host_contention", {}))
        activity_start = activity_contention.get("activity_start", {})
        activity_end = activity_contention.get("activity_end", {})
        contention_qualified = bool(
            contention_before.get("qualified") and contention_after.get("qualified") and
            activity_start.get("qualified") and activity_end.get("qualified"))
        error = ""
        if code != 0:
            error = f"child exit {code}"
        elif result is None:
            error = "child omitted result.json"
        elif result.get("provenance", {}).get("workload_identity") != workload_identity:
            error = "workload identity changed"
        elif result.get("provenance", {}).get("experiment", {}).get(
                "binary_sha256") != expected_binary_sha:
            error = "child binary provenance mismatch"
        elif result.get("provenance", {}).get("experiment", {}).get(
                "git_revision") != expected_revision:
            error = "child revision provenance mismatch"
        else:
            row = {**result["timings"], **result["profile"]}
            rows_by_arm[arm].append(row)
        records.append({
            "index": index,
            "arm": arm,
            "treatment_value": values[arm] if ab else "",
            "exit_code": code,
            "error": error,
            "artifact": str(artifact_dir),
            "host_contention": {
                "qualified": contention_qualified,
                "before": contention_before,
                "activity_start": activity_start,
                "activity_end": activity_end,
                "after": contention_after,
            },
            "result": result,
        })
        if error:
            failure = f"run {index}: {error}"
            break

    if (file_sha256(EMULATOR) != expected_binary_sha or git_revision() != expected_revision or
            file_sha256(boot) != boot_sha or file_sha256(apps) != apps_sha):
        failure = failure or "binary, revision, or private workload asset changed during batch"

    arm_summaries = {
        arm: bench_export.summarize(rows, metrics=SUMMARY_METRICS)
        for arm, rows in rows_by_arm.items() if rows
    }
    phashes = [record["result"]["timings"].get("activity_phash", "")
               for record in records if record.get("result")]
    phash_distances = [_hash_distance(phashes[0], value) for value in phashes] if phashes else []
    comparisons: dict[str, dict[str, float]] = {}
    if ab and "A" in arm_summaries and "B" in arm_summaries:
        for metric in SUMMARY_METRICS:
            left = arm_summaries["A"].get(metric)
            right = arm_summaries["B"].get(metric)
            if left and right and left["median"]:
                comparisons[metric] = {
                    "a_median": left["median"],
                    "b_median": right["median"],
                    "b_delta_pct": ((right["median"] - left["median"]) /
                                    left["median"] * 100.0),
                }
    complete = not failure and len(records) == len(schedule)
    calibration_metrics = ("guest_insns_per_s", "generated_entries_per_s")
    primary_cv = max((arm_summaries.get(arm, {}).get(metric, {}).get("cv_pct", 100.0)
                      for arm in (("A", "B") if ab else ("A",))
                      for metric in calibration_metrics), default=100.0)
    phash_qualified = bool(phash_distances and max(phash_distances) <= 8)
    host_contention_qualified = bool(
        complete and records and
        all(record.get("host_contention", {}).get("qualified") for record in records))
    timing_qualified = bool(
        complete and primary_cv < 5.0 and phash_qualified and host_contention_qualified)
    calibration_qualified = bool(
        not ab and timing_qualified)
    qualification_reasons = []
    if not complete:
        qualification_reasons.append("batch incomplete")
    if primary_cv >= 5.0:
        qualification_reasons.append(f"primary throughput CV {primary_cv:.2f}% >= 5%")
    if not phash_qualified:
        qualification_reasons.append("activity pHash did not qualify")
    if not host_contention_qualified:
        qualification_reasons.append("active competing emulator observed")
    summary = {
        "schema_version": 2,
        "mode": "ab" if ab else "aa-calibration",
        "experiment_id": experiment_id,
        "workload_identity": workload_identity,
        "workload_manifest": manifest,
        "binary_sha256": expected_binary_sha,
        "git_revision": expected_revision,
        "schedule": list(schedule),
        "runs_per_arm": runs if ab else None,
        "host_sample_seconds": sample_seconds,
        "runs": records,
        "arms": arm_summaries,
        "comparisons": comparisons,
        "activity_phash_distances_from_first": phash_distances,
        "primary_throughput_cv_pct": primary_cv,
        "host_contention_qualified": host_contention_qualified,
        "timing_qualified": timing_qualified,
        "qualification_reasons": qualification_reasons,
        "calibration_cv_pct": primary_cv if not ab else None,
        "calibration_qualified_for_small_ab": calibration_qualified if not ab else None,
        "complete": complete,
        "failure": failure,
    }
    (batch / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    for arm, arm_summary in arm_summaries.items():
        print("\n" + _format_summary(arm_summary, f"arm {arm}, {len(rows_by_arm[arm])} runs"))
    if phash_distances:
        print(f"\nactivity pHash distances from run 1: {phash_distances}")
    if not ab:
        verdict = "QUALIFIED" if calibration_qualified else "TOO NOISY FOR SMALL A/B"
        print(f"A/A calibration: {verdict} (core throughput CV={primary_cv:.2f}%)")
    else:
        verdict = "QUALIFIED" if timing_qualified else "NON-QUALIFYING"
        print(f"A/B timing: {verdict} ({'; '.join(qualification_reasons) or 'all gates passed'})")
    if failure:
        print(f"FAIL: {failure}")
    print(f"batch summary: {batch / 'summary.json'}")
    return 0 if complete else 1


def main(argv: list[str]) -> int:
    runs = max(1, int(os.environ.get("NS_E2E_WORKLOAD_RUNS", "1")))
    if runs > 1 or os.environ.get("NS_E2E_WORKLOAD_AB") == "1":
        return _run_batch(argv, runs)
    return _single_run(argv)


__all__ = [
    "ACTIVE_EMULATOR_CPU_PCT",
    "APM_TOOL",
    "DEFAULT_APPS",
    "DEFAULT_BOOT_922",
    "EMULATOR",
    "FINDER_OPEN_TIMEOUT_S",
    "HERE",
    "LifecycleLeaseError",
    "MAX_LOAD_PER_LOGICAL_CPU",
    "PROFILE",
    "SHEEPSHAVER",
    "SUMMARY_METRICS",
    "SlotRunner",
    "WORKLOADS",
    "Workload",
    "ab_schedule",
    "build_workload_journey",
    "classify_lease_refusal",
    "file_sha256",
    "format_slot_outcome",
    "git_revision",
    "main",
    "validate_launch_provenance",
    "wait_for_port",
]

session.install_shim_module(__name__, session, frozenset({
    "APM_TOOL",
    "EMULATOR",
    "LifecycleLeaseError",
    "SHEEPSHAVER",
    "SlotRunner",
    "classify_lease_refusal",
    "file_sha256",
    "format_slot_outcome",
    "git_revision",
    "validate_launch_provenance",
    "wait_for_port",
}))


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
