#!/usr/bin/env python3
"""Run the bounded #3116 DEC-copy trial on one pinned, freshly built binary.

Replay from an integrated observer checkout that still supports NS_WP3=none.
From that checkout's e2e directory, use its e2e venv:
  .venv/bin/python run_wp3_stage1.py --artifact-dir DIR --binary-sha256 SHA \
      --revision FULL_HEAD
The artifact directory must be fresh. A separate creator invocation owns each
run's native NVRAM, and the standard slot exclusively admits each private clone.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import uuid
from contextlib import suppress
from dataclasses import asdict
from pathlib import Path

import run_apps_922 as apps
from run_installed_target_check import _screen_verdict
from run_newworld import (
    LifecycleLeaseError, LifecycleLeaseNotPublished, LifecycleLeaseExited, stop_unbound_relay,
)
from run_newworld_workload import _validate_provenance
from run_newworld_benchmark import EMULATOR, SHEEP, file_sha256, git_revision, UNSET_TREATMENT_VALUE
from sse2e import adb_tail, fast_path, flush_wake, native_nvram, observe, system_alert, uidump
from sse2e import vm_policy
from sse2e.process_census import CensusUnmeasured
from sse2e import wp3_phase as phase

PROFILE = "newworld-native-product-v0228"
ROM_MD5 = "d69b40cf8fe0fa00c98c75dd41e888d4"
TREATMENT = "no-dec-ipl-copy"
DECISION = ("A", "B", "A", "B")  # A = control, B = treatment (SlotRunner arm names).
MAX_DECISION_ATTEMPTS = 6
PHASE_NAMES = ("app-begin", "app-active", "app-saved", "app-end")
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete."
SHUTDOWN_ACTION_PREFIX = "[BOOT] WP3 shutdown-action"
# #3451: both arms pin the explicit hybrid opt-out. This is a registered A/B whose arms are
# "v02.28 x VM off (declined)"; the product profile's default is now guest-controlled, and a
# default flip must not silently turn a registered comparison into a VM-on one.
COMMON = {"NS_UI_AUTH": "1", "NS_UI_FOREGROUND_SNAPSHOT": "1", "NS_INPUT_LOCKOUT": "1",
          "NS_NM_TRACE": "1", "NS_WINDOW_TITLE": "WP3-stage1", "NS_SHEEPSSL": "0",
          **vm_policy.PIN_HYBRID_ENV}
# #3175: WP3 keeps NS_NM_TRACE, and so runs with the JIT dispatch fast path OFF by design
# (`[JIT-FASTPATH] state=OFF held=NM_TRACE`, about twice the host work per boot). Why: health()
# checks every unexpected Notification Manager alert through authentic POWERDOWN, including one
# installed and removed again during shutdown, and checks it while the guest is still running.
# The queue reader (NS_NM_QUEUE) samples the queue only at guest idle, so it cannot see a
# notification that came and went between two idles. Both arms carry the same overlay, so the
# A/B comparison is unaffected; no WP3 timing is a product speed figure.
NM_TRACE_BY_DESIGN = ("NS_NM_TRACE: the through-POWERDOWN Notification Manager check counts "
                      "alerts installed and removed between guest idles, which the queue reader "
                      "cannot see (#3175)")
INSTRUMENTED = {"NS_CONTRACT_TRIPWIRE": "1", "NS_SAVEREC_DEPTH": "1", "NS_EXC_CENSUS": "1"}
SAVE_DIALOG_TITLES = ("", "Save", "Save As")
SAVE_DIALOG = tuple(system_alert.Allowed("SimpleText", title, "standard Save dialog")
                    for title in SAVE_DIALOG_TITLES)
TREATMENTS = {"A": "none", "B": TREATMENT}


def write(path: Path, data: dict) -> None:
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(data, indent=2) + "\n")
    temporary.replace(path)


def launch_arm(launch: dict, *, label: str, rundir: str, media: Path, ui: Path,
               binary_md5: str, instrumented: bool, arm: str) -> list[str]:
    expected = {"dry_run": "0", "profile": PROFILE, "label": label, "rom_md5": ROM_MD5,
                "binary_md5": binary_md5, "git_dirty": "no"}
    for key, value in expected.items():
        if launch.get(key) != value:
            raise phase.Refused(f"launch receipt {key} does not equal {value!r}")
    if not re.fullmatch(r"macho-loaded-v1:[0-9a-f]{64}", launch.get("binary_build_id", "")):
        raise phase.Refused("launch omitted the loaded build ID")
    if launch.get("host_exclusive") not in ("acquired", "inherited"):
        raise phase.Refused("exclusive admission unproven")
    tokens = [entry.split("=", 1) for entry in launch.get("env", "").split()]
    # The wrapper owns HOME via the lease. For this disk-serve profile, sheep
    # also passes the resolved spelling of SlotRunner's private ATA clone.
    private = {"HOME": rundir, "NS_M18_ATA_IMAGE": str(media),
               "NS_M18_DISK_ISO": str(media.resolve()), "NS_UI_DUMP_DIR": str(ui)}
    required = {**COMMON, **private, "NS_NVRAM_NATIVE_WIRE": "1",
                "NS_WP3": TREATMENTS[arm]}
    if instrumented:
        required.update(INSTRUMENTED)
    forbidden = (set(INSTRUMENTED) | {"NS_WP3"}) - required.keys()
    for name in required.keys() | forbidden:
        values = [entry[1] for entry in tokens if len(entry) == 2 and entry[0] == name]
        if values != ([required[name]] if name in required else []):
            raise phase.Refused(f"launch overlay for {name} differs from the registered arm")
    # Path overlays identify per-attempt files. The remaining overlays must be
    # identical within each series once the scheduled treatment is removed.
    return sorted("=".join(entry) for entry in tokens
                  if entry[0] not in (*private, "NS_WP3"))


def check_runtime(log: str, arm: str) -> None:
    def lines(prefix):
        return [line for line in log.splitlines() if line.startswith(prefix)]

    architecture = lines("[ARCHITECTURE] architecture=")
    wp3 = lines("[WP3] stages=")
    wanted = "[WP3] stages=" + ("none" if arm == "A" else TREATMENT) + " default_on=1"
    if (len(architecture) != 1
            or not re.fullmatch(r"\[ARCHITECTURE\] architecture=coherent source=\S+ "
                                r"rom=v02\.28 vm=off xlate=requested .*", architecture[0])
            or wp3 != [wanted] or not lines("[SYSV] osVersion=0x0922 ")
            or vm_policy.policy_failures(log, expect=vm_policy.HYBRID, disk_asks_for_vm=True)):
        raise phase.Refused("runtime profile, ROM, OS, memory, VM or WP3 treatment unproven")
    identity = lines("[ROMPATCH] NewWorld ROM identity ")
    cutover = lines("[ROM-COMPAT-CUTOVER]")
    if (len(identity) != 1 or f"container-md5={ROM_MD5} (v02.28)" not in identity[0]
            or len(cutover) != 1
            or not cutover[0].startswith("[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, ")
            or "legacy-mutators=skipped, identity=ecc6f29a," not in cutover[0]
            or "[ROM-COMPAT-PARITY]" in log
            or log.index(cutover[0]) >= log.index("[SYSV] osVersion=0x0922 ")):
        raise phase.Refused("exact sealed stock ROM patch path unproven")
    if not native_nvram.witness(log, "on")["ok"]:
        raise phase.Refused("native NVRAM owner not admitted")


def health(log: str, *, final: bool = False, instrumented: bool, dserr) -> dict:
    if observe.saw_guest_crash(log) or re.search(r"^(?:\[[^\n]+?\]\s+)?FATAL\b", log, re.M):
        raise RuntimeError("guest crash or fatal diagnostic")
    if "[SAVEREC-DEPTH] WARN depth=" in log:
        raise RuntimeError("save-record depth exceeded two")
    depths = [int(x) for x in re.findall(r"^\[SAVEREC-DEPTH\].*?\bmax_depth=(\d+)", log, re.M)]
    if any(depth > 2 for depth in depths):
        raise RuntimeError("save-record depth exceeded two")
    dies = dserr(log)
    if dies["status"] == "error":
        raise RuntimeError(f"DSErr {dies.get('code')}")
    # SlotRunner enables the guest clock trace. Once handed off, a host-owned
    # trace point is lost ownership, even if other endpoints still look healthy.
    clock = log.partition("[GUEST-CLOCK] OWNER=guest")[2]
    if ("[GUEST-CLOCK] WARN latch-unfired" in log or "[GUEST-CLOCK] OWNER=hardware" in log
            or re.search(r"^\[GUEST-CLOCK\].* owner=host\b", clock, re.M)):
        raise RuntimeError("guest clock ownership lost or refused")
    alerts = system_alert.scan_log(log, allow=SAVE_DIALOG)
    # Inspect readable installs even while the owned guest is running. Its
    # exit summary gates a clean verdict, but a live alert forbids retry now.
    nm = system_alert.scan_nm(log, through_poweroff=POWERDOWN)
    if alerts.status == "alert" or nm.status == "alert":
        raise RuntimeError((alerts if alerts.status == "alert" else nm).reason)
    if final:
        lines = log.splitlines()
        requests = [i for i, line in enumerate(lines) if line.startswith(system_alert.SHUTDOWN_MARKER)]
        poweroffs = [i for i, line in enumerate(lines) if line == POWERDOWN]
        if len(requests) == len(poweroffs) == 1 and requests[0] < poweroffs[0]:
            shutdown_modals(lines[requests[0] + 1:poweroffs[0]])
        start, end = log.rfind("[UI-AUTH] BEGIN "), log.rfind("[UI-AUTH] END ")
        if dies["status"] != "clean" or not 0 <= start < end or not clock or alerts.status != "clear":
            raise phase.Unmeasured("incomplete final DSErr, clock-owner or modal evidence")
        if nm.status != "clear":
            raise phase.Unmeasured(nm.reason)
        # The shared scanner counts readable alert records. A refused NMRec
        # read at dispatch leaves the record's alert status unknown.
        summaries = [line for line in log.splitlines() if line.startswith("[NM-TRACE] summary")]
        if len(summaries) != 1 or not re.fullmatch(
                r"\[NM-TRACE\] summary installs=\d+ alerts=\d+ removes=\d+ refused=0", summaries[0]):
            raise phase.Unmeasured("incomplete or refused Notification Manager trace")
        if instrumented and (len(depths) != 1 or not re.search(
                r"^\[SAVEREC-DEPTH\].*verdict=LIVE \(sampled lower bound\)", log, re.M)):
            raise phase.Unmeasured("save-record depth summary lacks liveness")
    return {"dserr": dies, "guest_clock": "owned" if clock else "unmeasured",
            "dialogs": alerts.to_dict(), "notification_manager": nm.to_dict(),
            "save_record_max_depth": depths[0] if depths else None}


class PhaseRequest(uidump.ProcessCensusRequest):
    def __init__(self, directory: Path, instrumented: bool):
        super().__init__(directory)
        self.request.pop("processes")
        self.request["ownership"] = "foreground-v1"
        if instrumented:
            self.request["contractPhase"] = "wp3-stage1-v1"


def owned_snapshot(runner, *, instrumented: bool, timeout: float = 12.0):
    request = PhaseRequest(runner.dump_dir, instrumented)
    try:
        runner.action(request.submit)
    except FileExistsError as exc:
        raise phase.Refused("a different UIDUMP request is in flight") from exc
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            reply = runner.action(request.poll)
            if reply is not None:
                done, data = reply
                if done.get("nonce") != request.nonce or data.get("nonce") != request.nonce:
                    raise phase.Refused("UIDUMP nonce mismatch")
                return done, data
            time.sleep(0.05)
    finally:
        # Cancellation is also lease-scoped. Do not touch the file after rollover.
        runner.action(request.cancel_unconsumed)
    raise phase.Unmeasured("no fresh nonce-paired foreground response before the deadline")


def check_foreground(name: str, owner, raw: dict) -> None:
    snap = uidump.Snapshot(raw)
    app = "SimpleText" if name in ("app-active", "app-saved", "save-dialog") else "Finder"
    expected = ("4150504c", "74747874") if app == "SimpleText" else ("464e4452", "4d414353")
    if not owner.named(app) or (owner.type_hex, owner.signature_hex) != expected:
        raise RuntimeError(f"{name}: qualified foreground is not {app}")
    if name == "save-dialog":
        dialog = snap.front_dialog()
        if (snap.front_window_is_dialog_record is not True or dialog is None
                or not dialog.visible or dialog.title not in SAVE_DIALOG_TITLES):
            raise RuntimeError("the save action did not reach the SimpleText Save dialog")
        try:
            uidump.find_item(dialog, text="Save", type="button", actionable=True)
            uidump.find_item(dialog, text="Cancel", type="button", actionable=True)
        except AssertionError as exc:
            raise phase.Unmeasured("Save dialog controls not authenticated") from exc
        return
    alert = system_alert.scan_snapshot(snap)
    if (raw.get("modalActive") is not False or snap.front_window_is_dialog_record is not False
            or alert.status == "alert"):
        raise RuntimeError(f"{name}: unexpected modal/dialog at phase boundary")
    front = snap.front_window()
    title = front.title if front is not None and front.visible else ""
    if name == "app-active" and not re.fullmatch(r"Untitled(?: \d+)?", title, re.I):
        raise phase.Unmeasured(f"foreground SimpleText has no visible untitled document ({title!r})")
    if name == "app-saved" and title != apps.SAVE_NAME:
        raise phase.Unmeasured(f"foreground document did not become {apps.SAVE_NAME!r} ({title!r})")


def score_phases(events: dict, app: dict, result: dict) -> None:
    required = {**events, **app}
    chain = ("ready", *PHASE_NAMES, "shutdown-request", "shutdown-action", "exit")
    missing = [name for name in chain if name not in required]
    if missing:
        raise phase.Unmeasured("missing WP3 phase boundaries " + ", ".join(missing))
    for start, end in zip(chain, chain[1:]):
        phase.deltas(f"{start} to {end}", required[start], required[end])
    # Both endpoints of active-to-saved are qualified SimpleText snapshots.
    # The wider window also includes returning to Finder after Quit.
    intervals = (("ready", "app-begin"), ("app-begin", "app-active"),
                 ("app-active", "app-saved"), ("app-active", "app-end"),
                 ("app-end", "shutdown-request"), ("shutdown-request", "shutdown-action"),
                 ("shutdown-action", "exit"))
    windows = result["windows"] = {}
    absent = []
    for start, end in intervals:
        name = f"{start} to {'POWERDOWN' if end == 'exit' else end}"
        try:
            windows[name] = phase.window(name, required[start], required[end])
        except phase.Unmeasured as exc:
            windows[name] = {"status": "UNMEASURED", "reason": str(exc)}
            absent.append(str(exc))
    if absent:
        raise phase.Unmeasured("; ".join(absent))


def shutdown_modals(lines: list[str]) -> list[tuple[str, str]]:
    """Collect observed modals and reject errors identifiable without the Return target."""
    observed = []
    for line in lines:
        app = observe.parse_app(line)
        candidate = re.match(r"^\[BOOT\] modal candidate fw=([0-9a-f]{8}) visible=1\b", line)
        if app is not None and app.modal:
            if app.title or (app.app and app.app != "Finder"):
                raise RuntimeError(f"unexpected shutdown modal: {line}")
            observed.append((app.win if app.app == "Finder" else "", line))
        elif candidate:
            observed.append((candidate[1], line))
    return observed


def shutdown_dialog(lines: list[str], pid: int) -> tuple[int, phase.ShutdownAction, list[str]]:
    """Qualify the real Return target and refuse any other observed modal."""
    actions = [(index, line) for index, line in enumerate(lines)
               if line.startswith(SHUTDOWN_ACTION_PREFIX)]
    if len(actions) != 1:
        if actions:
            raise phase.Refused("shutdown Return was dispatched more than once")
        shutdown_modals(lines)
        raise phase.Unmeasured("shutdown action target witness missing")
    index, line = actions[0]
    receipt = re.fullmatch(re.escape(SHUTDOWN_ACTION_PREFIX) +
                           r" pid=(\d+) actionAttempt=(\d+) targetWindow=([0-9a-f]{8})"
                           r" targetControl=([0-9a-f]{8}) status=(qualified|unexpected-action-title)",
                           line)
    if not receipt or int(receipt[1]) != pid:
        raise phase.Refused("shutdown action PID or receipt syntax invalid")
    action = phase.shutdown_action(int(receipt[2]), receipt[3], receipt[4])
    observed = shutdown_modals(lines)
    if receipt[5] != "qualified":
        raise phase.Unmeasured("shutdown Return target lacked the live Shut Down button title")
    for window, line in observed:
        if not window or int(window, 16) != int(action.window, 16):
            raise RuntimeError(f"unexpected shutdown modal: {line}")
    return index, action, [line for _, line in observed]


def check_shutdown(log: str, result: dict, slot: dict | None, *, pid: int,
                   instrumented: bool) -> dict[str, phase.Phase]:
    lines = log.splitlines()
    request = [i for i, line in enumerate(lines)
               if line.startswith("[BOOT] host shutdown requested")]
    powerdown = [i for i, line in enumerate(lines) if line == POWERDOWN]
    dump_done = "[DUMP-DONE] atexit dumps complete" in lines
    result["shutdown"] = {"request_count": len(request), "powerdown_count": len(powerdown),
                          "dump_done": "seen" if dump_done else "not armed (NS_TERM_DUMP)",
                          "slot": slot, "exit_code": result.get("shutdown_exit_code")}
    if (result.get("shutdown_exit_code") != 0 or slot is None or slot.get("exit") != 0
            or slot.get("timed_out") is not False or len(request) != 1 or len(powerdown) != 1
            or request[0] >= powerdown[0] or not observe.saw_clean_shutdown(log)):
        raise RuntimeError("missing authentic guest POWERDOWN or owned clean exit")
    start, stop = request[0], powerdown[0]
    if any(line.startswith(SHUTDOWN_ACTION_PREFIX) and not (start < index < stop)
           for index, line in enumerate(lines)):
        raise phase.Refused("shutdown Return receipt is outside the request-to-POWERDOWN window")
    action_index, action, observed = shutdown_dialog(lines[start + 1:stop], pid)
    result["shutdown"].update(action=asdict(action), observed_dialogs=observed,
                              dialog_dismissal="UNMEASURED")
    if instrumented:
        events = phase.log_events(log, pid)
        positions = {line.split()[1]: i for i, line in enumerate(lines) if line.startswith(phase.PREFIX)}
        needed = ("shutdown-request", "shutdown-action", "exit")
        if any(name not in events for name in needed):
            raise phase.Unmeasured("shutdown phase counter witness missing")
        passive = start + 1 + action_index
        # The producer emits the counter snapshot, then the passive receipt,
        # immediately before sending Return. Both precede guest POWERDOWN.
        if not (start < positions["shutdown-request"] < positions["shutdown-action"]
                < passive < stop < positions["exit"]):
            raise phase.Refused("shutdown events are outside the registered log boundaries")
        if events["shutdown-action"].action != action:
            raise phase.Refused("passive and instrumented shutdown action identities disagree")
        return events
    elif any(line.startswith(phase.PREFIX) for line in lines):
        raise phase.Refused("uninstrumented lifecycle emitted a WP3 phase observation")
    return {}


def run_attempt(artifacts: Path, registration: dict, arm: str, instrumented: bool) -> dict:
    result = {"arm": arm, "instrumented": instrumented, "profile": PROFILE, "rom": "v02.28",
              "os": "9.2.2", "memory": "coherent", "vm": "off/declined",
              "rom_68k_recompiler": "stock (pinned clean build, stock ROM and sanitized launch)",
              "verdict": "FATAL-HARNESS"}
    owner = {}
    launch_bound = False
    client = None
    try:
        binary_sha = file_sha256(EMULATOR)
        if binary_sha != registration["binary_sha256"] or git_revision() != registration["revision"]:
            raise phase.Refused("binary or revision changed before launch")
        binary_md5 = hashlib.md5(EMULATOR.read_bytes()).hexdigest()
        native = native_nvram.launch_inputs("on")
        if native.bundle != artifacts / "native-nvram" / "vm.sheepvm":
            raise phase.Refused("native NVRAM handoff does not belong to this attempt")
        overlay = {**COMMON, **(INSTRUMENTED if instrumented else {})}
        dserr = _screen_verdict().dserr_from_log
        result["native_nvram"] = native.record()
        runner, media, _ = apps._boot(
            "simpletext", artifacts, result, overlay, native=native, profile=PROFILE, owner=owner,
            expected_source=(Path(registration["source"]), registration["source_sha256"]))
        # The newer SlotRunner guard subsumes the file-mapping probe's exact
        # PID/start/rundir check, and also authenticates the live process tree.
        runner.verify()
        guard = runner.guard
        identity = guard.identity
        if identity.rundir_text != str(runner.run_dir) or identity.start < guard.invocation_start:
            raise phase.Refused("slot lease is not the exact fresh invocation")
        pid = identity.emulator_pid
        result["lease"] = {**identity.to_dict(), "invocation_pid": guard.invocation_pid,
                           "invocation_start": guard.invocation_start}
        launch = runner.launch_metadata()
        result["launch"] = launch
        result["matched_overlays"] = launch_arm(
            launch, label=identity.label, rundir=identity.rundir_text, media=media,
            ui=runner.dump_dir, binary_md5=binary_md5, instrumented=instrumented, arm=arm)
        try:
            binary, experiment, _ = _validate_provenance(runner)
        except RuntimeError as exc:
            raise phase.Refused(f"experiment launch provenance: {exc}") from exc
        result["launch_provenance"] = {"binary": str(binary), "experiment": experiment}
        launch_bound = True
        result["private_disk"] = str(media)
        app_phases = {}
        foreground_owners = {}

        def observe_boundary(name):
            log = runner.log_text()
            if instrumented:
                phase.check_live_differences(log)
            events = phase.log_events(log, pid) if instrumented else {}
            health(log, instrumented=instrumented, dserr=dserr)
            try:
                done, raw = owned_snapshot(runner, instrumented=instrumented and name != "save-dialog")
                write(artifacts / f"{name}.json", {"done": done, "snapshot": raw})
                error = raw.get("dserrCode", {})
                if (error.get("status") == "readable"
                        and error.get("valueHex") not in ("0000", "ffff")):
                    raise RuntimeError(f"{name}: guest DSErr {error.get('valueHex')}")
                foreground = uidump.validate_foreground(raw, done["nonce"])
                if raw.get("backend") != "A":
                    raise phase.Refused("qualified UIDUMP response omitted Backend A")
            except (CensusUnmeasured, TimeoutError) as exc:
                raise phase.Unmeasured(f"{name}: unqualified UIDUMP ({exc})") from exc
            if instrumented and name in PHASE_NAMES:
                reading = phase.capture(raw.get("contractPhase"), pid, 0, name)
                predecessor = app_phases[next(reversed(app_phases))] if app_phases else events.get("ready")
                if predecessor is not None:
                    phase.deltas(name, predecessor, reading)
                phase.require_no_difference(name, reading)
                app_phases[name] = reading
            elif "contractPhase" in raw:
                raise phase.Refused("unexpected contract instrumentation in lifecycle UIDUMP")
            check_foreground(name, foreground, raw)
            app = "SimpleText" if name in ("app-active", "app-saved", "save-dialog") else "Finder"
            if foreground != foreground_owners.setdefault(app, foreground):
                raise phase.Refused(f"{name}: foreground process changed within the journey")

        with uidump.lease_bound_snapshots(runner.verify):
            client = apps._ready(runner, artifacts, result, guarded=True)
            check_runtime(runner.log_text(), arm)
            apps._simpletext_activity(runner, runner.guarded_client(client), artifacts,
                                      phase=observe_boundary)

        def before_request():
            runner.verify()
            log = runner.log_text()
            if instrumented:
                phase.check_live_differences(log)
                phase.log_events(log, pid)
            health(log, instrumented=instrumented, dserr=dserr)
            if "[BOOT] host shutdown requested" in log:
                raise phase.Refused("shutdown request preceded the driver's only authorized request")

        log = apps._shutdown(runner, client, artifacts, result, before_request=before_request)
        client = None
        result["bootLogReceipts"] = fast_path.receipts(log, runner="WP3 stage 1",
                                                       expected_off=NM_TRACE_BY_DESIGN)
        if instrumented:
            phase.check_live_differences(log)
        missing = []
        try:
            events = check_shutdown(log, result, runner.slot_outcome(), pid=pid,
                                    instrumented=instrumented)
        except phase.Unmeasured as exc:
            events = {}
            missing.append(str(exc))
        result["phase_events"] = {key: asdict(value) for key, value in events.items()}
        # An unavailable phase witness should not mask an independently
        # observed alert, or vice versa.
        try:
            result.update(health(log, final=True, instrumented=instrumented, dserr=dserr))
        except phase.Unmeasured as exc:
            missing.append(str(exc))
        if missing:
            raise phase.Unmeasured("; ".join(missing))
        result["adb_tail"] = adb_tail.read(log)
        result["flush_wake"] = flush_wake.read(log)
        result["schedule"] = apps.su_tokens(result)
        result["delivery_census"] = [line for line in log.splitlines()
                                     if line.startswith("[EXC-CENSUS] total ")]
        if instrumented and len(result["delivery_census"]) != 1:
            raise phase.Unmeasured("missing exception delivery summary")
        apps._simpletext_readback(media, result)
        runner.copy_artifacts(artifacts)
        if file_sha256(EMULATOR) != binary_sha or git_revision() != registration["revision"]:
            raise phase.Refused("binary or revision changed during the attempt")
        if instrumented:
            score_phases(events, app_phases, result)
        result["verdict"] = "PASS"
    except phase.Difference as exc:
        result.update(verdict="FALSIFIED", error=str(exc))
    except (phase.Refused, LifecycleLeaseError) as exc:
        result.update(verdict="FATAL-HARNESS", error=str(exc))
        if isinstance(exc, LifecycleLeaseNotPublished):
            result["verdict"] = "UNMEASURED"
        elif isinstance(exc, LifecycleLeaseExited) and owner.get("runner") is not None:
            try:
                result["slot_outcome"] = owner["runner"].guest_exit_outcome()
                result["verdict"] = "FAIL"
            except LifecycleLeaseError:
                pass
    except apps.GuestSoftwareUpdateStall as exc:
        result.update(verdict="UNMEASURED", retryable=False, error=str(exc))
    except (phase.Unmeasured, apps.MissingMedia, native_nvram.Unavailable) as exc:
        result.update(verdict="UNMEASURED", error=str(exc))
    except (OSError, ValueError) as exc:
        result.update(verdict="FATAL-HARNESS", error=str(exc))
    except RuntimeError as exc:
        result.update(verdict="FAIL", error=str(exc))
    finally:
        if client is not None:
            with suppress(Exception):
                client.close()
        runner = owner.get("runner")
        if runner is not None:
            if result["verdict"] != "PASS":
                # Read via the pinned lease before cleanup. A failed lifecycle
                # can still contain a valid, authenticated counterexample.
                failure_evidence = {}
                log = runner.report_log(failure_evidence)
                if log is not None and runner.guard is not None:
                    (artifacts / "emulator.log").write_text(log)
                    result.setdefault("phase_events", {})
                    result.setdefault("adb_tail", adb_tail.read(log))
                    result.setdefault("flush_wake", flush_wake.read(log))
                    result.setdefault("schedule", apps.su_tokens(result))
                    result.setdefault("dserr", dserr(log))
                    if "shutdown" not in result:
                        with suppress(RuntimeError):
                            check_shutdown(log, result, failure_evidence.get("slot_outcome"),
                                           pid=runner.guard.identity.emulator_pid,
                                           instrumented=instrumented)
                    if launch_bound and result["verdict"] == "UNMEASURED":
                        # Lifecycle helpers can stop on missing evidence before
                        # the final checks run. The owned log may already have
                        # a positive failure that forbids a retry.
                        try:
                            health(log, final=POWERDOWN in log.splitlines(),
                                   instrumented=instrumented, dserr=dserr)
                        except phase.Unmeasured:
                            pass
                        except RuntimeError as exc:
                            result["other_failure"] = {"verdict": "UNMEASURED",
                                                       "error": result["error"]}
                            result.update(verdict="FAIL", error=str(exc))
                    if instrumented and result["verdict"] != "FALSIFIED":
                        try:
                            phase.check_live_differences(log)
                            phase.log_events(log, runner.guard.identity.emulator_pid)
                        except phase.Difference as exc:
                            try:
                                if not launch_bound:
                                    raise phase.Refused("exact launch arm unproven")
                                check_runtime(log, arm)
                            except phase.Refused as refusal:
                                result["unscored_difference"] = {"observation": str(exc),
                                                                "reason": str(refusal)}
                            else:
                                result["other_failure"] = {"verdict": result["verdict"],
                                                           "error": result["error"]}
                                result.update(verdict="FALSIFIED", error=str(exc))
                        except (phase.Refused, phase.Unmeasured):
                            pass
            if runner.guard is not None:
                try:
                    runner.terminate()
                except (OSError, subprocess.TimeoutExpired) as exc:
                    result["cleanup_error"] = str(exc)
            elif runner.is_running():
                # Before the lease exists, only the original unreaped relay
                # is signalable. Its wrapper may otherwise boot unattended.
                try:
                    result["unbound_relay_cleanup"] = stop_unbound_relay(runner.proc, None)
                except OSError as exc:
                    result["cleanup_error"] = str(exc)
            if runner.is_running():
                # The independent slot timeout still owns cleanup. Preserve
                # the private image while it may be open and stop the campaign.
                result["cleanup_pending"] = str(owner["work"])
                if result["verdict"] != "FALSIFIED":
                    result.update(verdict="FATAL-HARNESS", error="relay still owns the private clone")
        work = owner.get("work")
        if work and work.exists() and "cleanup_pending" not in result:
            try:
                shutil.rmtree(work)
            except OSError as exc:
                result["cleanup_pending"] = str(work)
                if result["verdict"] != "FALSIFIED":
                    result.update(verdict="FATAL-HARNESS", error=f"private clone cleanup failed: {exc}")
        write(artifacts / "result.json", result)
    return result


def schedule(run, summary: dict, persist) -> str:
    """A null retries the same position, and every attempted boot uses the cap."""
    matched = {}
    attempts = summary["attempts"]
    replacements = MAX_DECISION_ATTEMPTS - len(DECISION)
    for instrumented, series in ((True, DECISION), (False, ("A", "B"))):
        index = 0
        while index < len(series):
            if instrumented and len(attempts) == MAX_DECISION_ATTEMPTS:
                return "UNMEASURED"
            arm = series[index]
            result = run(len(attempts) + 1, arm, instrumented)
            attempts.append(result)
            verdict = result["verdict"]
            current = result.get("matched_overlays")
            if current is not None:
                common = [entry for entry in current if entry.split("=", 1)[0] not in INSTRUMENTED]
                if common != matched.setdefault("common", common):
                    summary["error"] = "fixed launch overlays differed across attempts"
                    result["campaign_refusal"] = summary["error"]
                    persist()
                    return "FATAL-HARNESS"
            persist()
            if (verdict == "UNMEASURED" and instrumented and replacements
                    and result.get("retryable", True)):
                replacements -= 1
                continue
            if verdict != "PASS":
                return verdict
            index += 1
    return "PASS"


def child_env(registration: dict, arm: str) -> dict:
    # Use the pinned profile and argv overlays as the only emulator controls.
    # Inherited research switches, slot binaries and admission roots could
    # silently change either arm or enqueue it on a different host lock.
    prefixes = ("NS_", "SHEEP_", "SDL_", "DYLD_", "LD_")
    clean = {key: value for key, value in os.environ.items()
             if not key.startswith(prefixes) and key not in ("PYTHONPATH", "PYTHONHOME")}
    return {**clean, "NS_E2E_EXPERIMENT_ID": registration["experiment"],
            "NS_E2E_ARM": arm, "NS_E2E_TREATMENT_ENV": "NS_WP3",
            "NS_E2E_TREATMENT_VALUE": TREATMENTS[arm],
            "NS_E2E_EXPECTED_BINARY_SHA256": registration["binary_sha256"],
            "NS_E2E_EXPECTED_GIT_REVISION": registration["revision"]}


def campaign(root: Path, sha: str, revision: str) -> int:
    root.mkdir(mode=0o700, parents=True)
    summary = {"revision": revision, "binary_sha256": sha, "experiment": uuid.uuid4().hex,
               "attempts": [], "verdict": "FATAL-HARNESS"}

    def persist():
        write(root / "campaign.json", summary)

    try:
        if os.environ.get("SHEEP_NVRAM_HANDOFF"):
            raise phase.Refused("campaign requires a fresh NVRAM creator for every attempt")
        if git_revision() != revision or file_sha256(EMULATOR) != sha:
            raise phase.Refused("preflight binary or revision differs from the registered identity")
        env = child_env(summary, "A")
        # Use the same sanitized environment in preflight and during the
        # journey. The public app lane's ambient disk/profile overrides would
        # otherwise defeat source pinning.
        source = Path(subprocess.check_output([str(SHEEP), "resolve", apps.DISK_ASSET],
                                             env=env, text=True).strip()).resolve(strict=True)
        preflight = subprocess.run([str(SHEEP), "preflight", "--profile", PROFILE,
                                    "--system", str(source)], env=env, text=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (root / "preflight.txt").write_text(preflight.stdout)
        if preflight.returncode:
            raise phase.Refused("named product arm preflight refused")
        summary.update(source=str(source), source_sha256=file_sha256(source))
        persist()

        def run(number, arm, instrumented):
            artifacts = root / f"{number:02d}-{'decision' if instrumented else 'lifecycle'}-{arm}"
            artifacts.mkdir(mode=0o700)
            args = ["--artifact-dir", str(artifacts), "--attempt", arm,
                    "--series", "decision" if instrumented else "lifecycle"]
            # One invocation of the ordinary NVRAM creator per private clone.
            # Run this relay under the cleaned environment while retaining
            # the creator's typed handoff within its own subprocess.
            command = [sys.executable, str(Path(__file__).resolve()), *args, "--create-nvram"]
            child = subprocess.run(command, env=child_env(summary, arm))
            receipt = artifacts / "result.json"
            if not receipt.is_file():
                return {"verdict": "FATAL-HARNESS", "arm": arm, "instrumented": instrumented,
                        "artifact_dir": str(artifacts), "error": f"no attempt receipt (exit {child.returncode})"}
            result = json.loads(receipt.read_text())
            if (result.get("arm") != arm or result.get("instrumented") is not instrumented
                    or child.returncode != exit_code(result["verdict"])):
                raise phase.Refused("attempt receipt and supervised child exit disagree")
            return {**result, "artifact_dir": str(artifacts)}

        summary["verdict"] = schedule(run, summary, persist)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, phase.Refused) as exc:
        summary["error"] = str(exc)
    persist()
    print(f"WP3-STAGE1: {summary['verdict']} ({len(summary['attempts'])} attempts), {root}")
    return exit_code(summary["verdict"])


def exit_code(verdict: str) -> int:
    return {"PASS": 0, "FAIL": 1, "FALSIFIED": 1, "UNMEASURED": 4,
            "FATAL-HARNESS": 2}[verdict]


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0], epilog=__doc__.split("\n\n")[1])
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--binary-sha256")
    parser.add_argument("--revision")
    parser.add_argument("--attempt", choices=tuple(TREATMENTS), help=argparse.SUPPRESS)
    parser.add_argument("--series", choices=("decision", "lifecycle"), help=argparse.SUPPRESS)
    parser.add_argument("--create-nvram", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    path = args.artifact_dir.resolve()
    if args.attempt:
        registration = json.loads((path.parent / "campaign.json").read_text())
        if (args.series is None or os.environ.get("NS_E2E_EXPERIMENT_ID") != registration["experiment"]
                or os.environ.get("NS_E2E_ARM") != args.attempt):
            parser.error("attempt lacks the campaign's scheduled identity")
        if args.create_nvram:
            command = ["--artifact-dir", str(path), "--attempt", args.attempt, "--series", args.series]
            try:
                return native_nvram.wrap(command, Path(__file__).resolve(), path / "native-nvram")
            except native_nvram.Unavailable as exc:
                write(path / "result.json", {"verdict": "FATAL-HARNESS", "arm": args.attempt,
                      "instrumented": args.series == "decision", "error": str(exc)})
                return 2
        result = run_attempt(path, registration, args.attempt, args.series == "decision")
        return exit_code(result["verdict"])
    if (args.series or args.create_nvram or not re.fullmatch(r"[0-9a-f]{64}", args.binary_sha256 or "")
            or not re.fullmatch(r"[0-9a-f]{40}", args.revision or "")):
        parser.error("a full lowercase binary SHA-256 and Git revision are required")
    if path.exists() or any(char.isspace() for char in str(path)):
        parser.error("artifact directory must be fresh and contain no whitespace")
    return campaign(path, args.binary_sha256, args.revision)


if __name__ == "__main__":
    sys.exit(main())
