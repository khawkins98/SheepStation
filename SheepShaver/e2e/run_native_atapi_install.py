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
from sse2e.vnc import Vnc

import run_newworld
import run_newworld_virtual_memory as vm_gate
import run_installed_target_check as product_target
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


def installer_copy_failure_outcome(*, observed: float, deadline: float,
                                   process_returncode: int | None) -> str:
    """Disambiguate the copy waiter's shared terminal error using its observed boundary.

    drive_installer exits its loop both when its deadline expires and when the packaged
    emulator exits. This runner owns the process, so it can report an early exit distinctly.
    If the child is first observed after the deadline, blocking UI sampling means the exit
    may have occurred on either side of it; preserve that ambiguity in the result.
    """
    if process_returncode is not None:
        if observed < deadline:
            return "guest-exited-before-copy-deadline"
        return "guest-exit-observed-after-copy-deadline"
    if observed >= deadline:
        return "copy-deadline-expired"
    return "runner-error"


def write_installer_copy_stage_result(artifacts: Path, *, outcome: str,
                                      timeout: float, started: float,
                                      deadline: float,
                                      observed: float, process_returncode: int | None,
                                      error: str | None = None,
                                      copy_phase: dict[str, object] | None = None) -> Path:
    """Persist the effective copy budget and terminal observation beside stage artifacts."""
    result = {
        "schema": "native-installer-copy-stage/1",
        # These budgets use the host monotonic clock, not guest ticks or work.
        "deadlineBasis": "host-monotonic-wall",
        "outcome": outcome,
        "effectiveTimeoutSeconds": timeout,
        "startedMonotonic": started,
        "deadlineMonotonic": deadline,
        "observedMonotonic": observed,
        "elapsedSeconds": max(0.0, observed - started),
        "guestProcessExitCode": process_returncode,
    }
    if error is not None:
        result["error"] = error
    if copy_phase is not None:
        result["copyPhase"] = copy_phase
    path = artifacts / "installer-copy-stage-result.json"
    path.write_text(json.dumps(result, indent=2) + "\n")
    return path


def installer_copy_generation(vm_home: Path | None, emulator_pid: int | None) -> dict[str, object]:
    """Reuse the live kernel/config/lease join; logs never supply generation identity."""
    if vm_home is None or emulator_pid is None:
        return {"status": "UNMEASURED", "reason": "no owned VM HOME/emulator supplied"}
    try:
        measured = {"collectedBeforePhaseEntryMonotonic": time.monotonic(),
                    "collectedBeforePhaseEntryEpoch": time.time()}
        import run_golden_path as golden
        listing = subprocess.run(["ps", "-p", str(emulator_pid), "-o", "args="],
                                 capture_output=True, text=True, timeout=2.0)
        guest = (golden._stage_guest(emulator_pid, listing.stdout.strip(),
                                    {vm_home.resolve()}) if listing.returncode == 0 else None)
        if guest is not None:
            return {"status": "BOUND_BEFORE_PHASE_ENTRY", **measured, "home": str(vm_home.resolve()),
                    "guest": {**guest._asdict(), "run_dir": str(guest.run_dir)}}
    except Exception as exc:
        return {"status": "UNMEASURED", "reason": str(exc)}
    return {"status": "UNMEASURED", "reason": "live kernel/HOME/lease join unavailable"}


class LifecycleObservations:
    """Optional host observations owned by this install attempt, never progress scores."""

    def __init__(self, artifacts: Path, owner=None):
        self.owner = owner
        self.path = artifacts / "lifecycle.json"
        self.record = {
            "attemptId": uuid.uuid4().hex,
            "startedEpoch": time.time(),
            "clockBasis": "host-monotonic-wall",
            "units": "seconds",
            "limits": "Host observation times, not guest event times or guest work. "
                      "Launch request includes admission/queue delay. READY is observed only "
                      "at existing probes; absence is UNMEASURED. Generation is sampled at "
                      "the observation, not continuous custody. Missing later events do not "
                      "establish failure or completion.",
            "events": [],
        }
        self.result: dict[str, object] = {"observationStatus": "partial"}

    def persist(self) -> None:
        try:
            self.path.write_text(json.dumps(
                {**self.result, "phaseObservations": self.record}, indent=2) + "\n")
        except Exception as exc:
            # Optional diagnostics must not replace a guest/input failure, even on disk full.
            print(f"lifecycle observation unavailable: {exc}", file=sys.stderr)

    def observe(self, phase: str, boundary: str, *, vm_home: Path | None = None,
                boot_log: Path | None = None, event: dict[str, object] | None = None,
                generation: dict[str, object] | None = None) -> None:
        try:
            observed = time.monotonic() if event is None else event["monotonic"]
            if (isinstance(observed, bool) or not isinstance(observed, (float, int))
                    or not math.isfinite(observed) or observed < 0):
                raise ValueError("invalid host monotonic observation")
            if generation is None:
                try:
                    if self.owner is not None:
                        pid = self.owner.pid_for_log(boot_log) if boot_log else None
                    else:
                        pid = installer.managed_emulator_pid(vm_home) if vm_home else None
                    generation = installer_copy_generation(vm_home, pid)
                except Exception as exc:
                    generation = {"status": "UNMEASURED", "reason": str(exc)}
            # The owning kernel/HOME/lease join already checks the raw PID/start/rundir
            # token. This EXTRA join compares existing directory identities: macOS turns
            # /tmp into /private/tmp in the boot-log link while the lease keeps /tmp.
            # Path equality alone never grants identity, and missing paths must refuse.
            if generation.get("status") == "BOUND_BEFORE_PHASE_ENTRY":
                try:
                    run_dir = Path(generation["guest"]["run_dir"])
                    same_run = (boot_log is not None and boot_log.name == "boot.log"
                                and boot_log.is_file() and run_dir.is_dir()
                                and run_dir.samefile(boot_log.parent)
                                and generation["guest"]["start"] >=
                                int(self.record["startedEpoch"]))
                except (OSError, KeyError, TypeError, ValueError):
                    same_run = False
                if not same_run:
                    generation = {"status": "UNMEASURED",
                                  "reason": "boot/generation mismatch, missing input or "
                                            "pre-attempt lease"}
            row = {"phase": phase, "boundary": boundary, "observedMonotonic": observed,
                   "generation": generation,
                   "bootLog": str(boot_log) if boot_log else None}
            self.record["events"].append(row)
            self.persist()
        except Exception as exc:
            print(f"lifecycle observation unavailable: {exc}", file=sys.stderr)

    def installer_ready(self, boot_log: Path, vm_home: Path | None, *,
                        read_log: Callable[[], str] | None = None) -> None:
        if any(e["phase"] == "installer-boot" and e["boundary"] == "READY-observed"
               for e in self.record["events"]):
            return
        try:
            text = read_log() if read_log is not None else boot_log.read_text(errors="replace")
            boundary = ("READY-observed" if "[READY] desktop settled" in text
                        else "READY-unmeasured")
        except OSError:
            boundary = "READY-unmeasured"
        self.observe("installer-boot", boundary, vm_home=vm_home, boot_log=boot_log)

    def finish(self, result: dict[str, object], *, required: bool = False) -> None:
        self.result = result
        if not required:
            self.persist()
            return
        # Only the added observations are optional. The pre-existing terminal
        # lifecycle file remains required evidence: disk full must not become PASS.
        try:
            json.dumps(self.record, allow_nan=False)
        except Exception as exc:
            print(f"lifecycle observation unavailable: {exc}", file=sys.stderr)
            payload = result
        else:
            payload = {**result, "phaseObservations": self.record}
        self.path.write_text(json.dumps(payload, indent=2) + "\n")


PENDING_LIFECYCLE: LifecycleObservations | None = None


# Slot rundir records kept beside the stage artifacts (README-slots "runs/<ts>.<pid>/"). All
# are small text files (the installer boot.log is ~300 KB); disk images, jit_diag.log and the
# 256 MiB RAM image are deliberately not in this list.
INSTALLER_RUNDIR_RECORDS = (
    ("boot.log", "installer-boot.log"),
    ("launch", "installer-launch"),
    ("lease.snapshot", "installer-lease.snapshot"),
    ("verdict", "installer-verdict"),
    ("host-conditions", "installer-host-conditions"),
    ("prefs", "installer-prefs"),
)
INSTALLER_RUN_EVIDENCE = "installer-run-evidence.json"


def installer_lease_emulator(boot_log: Path) -> tuple[int | None, str]:
    """The live emulator PID for exactly this installer rundir, from its slot lease.

    Identity comes from the lease (README-slots: `slotN/lease` beside `slotN/runs/<ts>.<pid>/`),
    never from a log line, and only when the lease's own `rundir=` resolves to the directory
    holding this boot.log. A lease that names another run, lacks a numeric `emu_pid`, or has
    already recorded `end=` yields None, so a recycled slot can never route the SIGTERM to a
    different agent's emulator. Returns (pid or None, reason).
    """
    rundir = boot_log.parent
    lease = rundir.parent.parent / "lease"
    try:
        text = lease.read_text(errors="replace")
    except OSError:
        return None, f"no slot lease at {lease}"
    fields: dict[str, str] = {}
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep:
            fields[key] = value
    recorded = fields.get("rundir", "")
    try:
        same_run = bool(recorded) and Path(recorded).resolve() == rundir.resolve()
    except OSError:
        same_run = False
    if not same_run:
        return None, f"slot lease names another run ({recorded or 'no rundir='})"
    if "end" in fields:
        return None, "slot lease already released (end= recorded)"
    pid = fields.get("emu_pid", "")
    if not pid.isdigit():
        return None, "slot lease lacks a numeric emu_pid"
    return int(pid), "slot lease rundir matches"


def open_installer_record(path: Path, identity: tuple[int, int] | None = None):
    """Open a slot record without following a replacement link or blocking on a FIFO."""
    stream = open(path, "rb", opener=lambda name, flags: os.open(
        name, flags | os.O_NOFOLLOW | os.O_NONBLOCK))
    try:
        info = os.fstat(stream.fileno())
        if (not stat.S_ISREG(info.st_mode)
                or (identity is not None and (info.st_dev, info.st_ino) != identity)):
            raise OSError(f"installer record is not the expected regular file: {path}")
    except BaseException:
        stream.close()
        raise
    return stream


@dataclass
class InstallerBootLogPin:
    """The log leaf admitted with a live slot lease for an explicit ATA ring arm."""
    path: Path
    identity: tuple[int, int] | None = None
    stream: BinaryIO | None = None

    def bind(self) -> None:
        # Hold the original inode open so it cannot be recycled into a substitute.
        self.stream = open_installer_record(self.path)
        info = os.fstat(self.stream.fileno())
        self.identity = (info.st_dev, info.st_ino)

    def close(self) -> None:
        if self.stream is not None:
            self.stream.close()
            self.stream = None
        self.identity = None

    def open(self):
        if self.identity is None:
            raise OSError(f"installer boot log was not pinned: {self.path}")
        return open_installer_record(self.path, self.identity)

    def read_text(self) -> str:
        with self.open() as stream:
            return stream.read().decode("utf-8", errors="replace")

    def read_available(self) -> str:
        try:
            return self.read_text()
        except OSError:
            return ""

    def read_required(self) -> str:
        try:
            return self.read_text()
        except OSError as exc:
            self.identity = None
            raise JourneyUnmeasured(f"installer ATA access-ring log unavailable: {exc}") from exc


def installer_ata_ring_receipt(
    text: str, requested_limit: int, *, lease_matched: bool,
) -> dict[str, object]:
    """Score an explicit ring arm from the emulator's own taskfile and exit markers."""
    configs = list(re.finditer(r"^\[ATA-ACCESS-RING-CONFIG\] (.*)$", text, re.MULTILINE))
    dumps = list(re.finditer(r"^\[ATA-ACCESS-RING\] (.*)$", text, re.MULTILINE))
    drains = list(re.finditer(r"^\[DUMP-DONE\] atexit dumps complete$", text, re.MULTILINE))
    config_values = [match.group(1) for match in configs]
    dump_values = [match.group(1) for match in dumps]
    # The on arm needs a live recording witness. The off arm needs a complete
    # drain and positive configuration evidence, since silence alone is ambiguous.
    matched_config = (config_values == [f"limit={requested_limit}"] and len(drains) == 1
                      and configs[0].start() < drains[0].start())
    matched_recording = (
        matched_config and len(dumps) == 1
        and configs[0].start() < dumps[0].start() < drains[0].start()
        and re.fullmatch(
            r"accesses=[1-9][0-9]* runs=[1-9][0-9]* showing_last=[1-9][0-9]* pc_source=access",
            dump_values[0]) is not None)
    verified = (lease_matched and matched_config
                and (matched_recording if requested_limit else not dumps))
    return {"requestedLimit": requested_limit, "config": config_values, "dumps": dump_values,
            "dumpDone": len(drains) == 1, "leaseMatched": lease_matched,
            "status": "VERIFIED" if verified else "UNMEASURED"}


def retain_installer_run_evidence(artifacts: Path, boot_log: Path,
                                  proc: subprocess.Popen[str], *, outcome: str,
                                  stop_emulator: bool,
                                  error: BaseException | None = None,
                                  capture=None, owned_pid=None,
                                  ata_access_ring_limit: int | None = None,
                                  ata_ring_lease: run_newworld.LifecycleLeaseIdentity | None = None,
                                  boot_log_pin: InstallerBootLogPin | None = None,
                                  ) -> dict[str, object]:
    """Copy the installer's slot rundir records into the stage artifacts, after its exit drain.

    Why (#2524): before this, only the installer shutdown-error branch copied the installer
    boot.log. A copy-error alert ("Problems were encountered reading the source file"), copy
    timeout or harness error left the log -- and the [TERM-DUMP] ATA/ATAPI exit counters and
    [EXIT-RAMDUMP] line that #2558 arms -- in a slot rundir that is recycled within hours.

    With `stop_emulator`, a still-running installer emulator is first SIGTERMed by its exact
    lease PID and waited for (installer.capture_on_timeout, the #2569 timeout capture), so
    the NS_TERM_DUMP drain prints the exit counters before the copy, describing the guest at
    the failure rather than after cleanup's Power key. That SIGTERM is the one cleanup would
    send anyway; it only moves earlier. Nothing here reads or changes a verdict, and every
    error is swallowed into the receipt so it cannot mask the journey's own exception.

    Not established: a copied log without [DUMP-DONE] has UNPRINTED counters, not zeros (the
    drain was disarmed, cut short, or the process was SIGKILLed). The receipt names what was
    copied; an absent record means it was absent at copy time, not that the run lacked it.
    """
    global LAST_COPY_VERDICT, LAST_PATCH_RECEIPT
    capture = installer.capture_on_timeout if capture is None else capture
    record: dict[str, object] = {
        "schema": "native-installer-run-evidence/1",
        "outcome": outcome,
        "observedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "bootLog": str(boot_log),
        "rundir": str(boot_log.parent),
        "stop": None,
        "kept": {},
        "missing": [],
        "limits": "Copies the slot rundir as found after the stop; no verdict is read or "
                  "changed. Counters without dumpDone are UNPRINTED, not zero.",
    }
    if error is not None:
        record["error"] = {"type": type(error).__name__, "message": str(error)[:2000]}
        if isinstance(error, InstallerLeaseRefusal):
            record["leaseRefusal"] = error.record
    try:
        copy_result = json.loads(
            (artifacts / "installer-copy-stage-result.json").read_text())
        if isinstance(copy_result, dict):
            record["copyStageOutcome"] = copy_result.get("outcome")
    except (OSError, ValueError):
        record["copyStageOutcome"] = None
    if stop_emulator:
        try:
            if proc.poll() is not None:
                record["stop"] = {"performed": False,
                                  "reason": f"launch process already exited ({proc.poll()})"}
            else:
                pid, reason = ((owned_pid(), "live install claim and pinned slot lease") if owned_pid
                               else installer_lease_emulator(boot_log))
                if pid is None:
                    record["stop"] = {"performed": False, "reason": reason}
                else:
                    record["stop"] = {"performed": True, "identity": reason,
                                      **capture(pid, proc)}
        except Exception as exc:
            record["stop"] = {"performed": False, "reason": f"stop failed: {exc}"}
    for source_name, kept_name in INSTALLER_RUNDIR_RECORDS:
        source = boot_log.parent / source_name
        try:
            if ata_access_ring_limit is None:
                shutil.copyfile(source, artifacts / kept_name)
            else:
                # For explicit arms, read the log from its pinned inode and reject links
                # in the other slot records as well. A partial run can still keep them.
                if source_name == "boot.log":
                    if boot_log_pin is None:
                        raise OSError(f"installer boot log was not pinned: {source}")
                    handle = boot_log_pin.open()
                else:
                    handle = open_installer_record(source)
                # Publish from a private staging leaf so a stale artifact link
                # cannot redirect the copy or stand in for a partially copied log.
                with handle, tempfile.TemporaryDirectory(dir=artifacts) as staging:
                    staged = Path(staging) / kept_name
                    with staged.open("wb") as destination:
                        shutil.copyfileobj(handle, destination)
                    staged.replace(artifacts / kept_name)
            record["kept"][kept_name] = {"source": str(source),
                                         "bytes": (artifacts / kept_name).stat().st_size}
        except OSError as exc:
            record["missing"].append({"source": str(source), "reason": str(exc)})
    if "installer-lease.snapshot" not in record["kept"]:
        # The wrapper publishes lease.snapshot only after it has released the slot, which
        # can lag the stop above. Keep the live slot lease instead, but only while it still
        # names this rundir, so a successor run's lease is never filed as this one's.
        lease = boot_log.parent.parent.parent / "lease"
        try:
            if ata_access_ring_limit is None:
                text = lease.read_text(errors="replace")
            else:
                with open_installer_record(lease) as handle:
                    text = handle.read().decode("utf-8", errors="replace")
            names = [line.partition("=")[2] for line in text.splitlines()
                     if line.startswith("rundir=")]
            if names and Path(names[-1]).resolve() == boot_log.parent.resolve():
                (artifacts / "installer-slot-lease").write_text(text)
                record["kept"]["installer-slot-lease"] = {"source": str(lease),
                                                          "bytes": len(text.encode())}
        except OSError as exc:
            record["missing"].append({"source": str(lease), "reason": str(exc)})
    try:
        text = ((artifacts / "installer-boot.log").read_text(errors="replace")
                if "installer-boot.log" in record["kept"] else "")
    except OSError:
        text = ""
    if ata_access_ring_limit is not None:
        # The convenience log link is not a launch identity. Match the wrapper's
        # final snapshot against the live lease pinned when this supervisor started.
        lease_matched = False
        if (ata_ring_lease is not None and boot_log == ata_ring_lease.run_dir / "boot.log"
                and not boot_log.is_symlink() and "installer-lease.snapshot" in record["kept"]
                and not (boot_log.parent / "lease.snapshot").is_symlink()):
            try:
                snapshot = newworld.key_value_file(artifacts / "installer-lease.snapshot")
                expected = ata_ring_lease.to_dict()
                expected.pop("lease")
                lease_matched = (snapshot.get("end", "").isdigit()
                                 and all(snapshot.get(key) == str(value)
                                         for key, value in expected.items()))
            except OSError:
                pass
        record["ataAccessRing"] = installer_ata_ring_receipt(
            text, ata_access_ring_limit, lease_matched=lease_matched)
        if ata_ring_lease is not None:
            record["ataAccessRing"]["pinnedLease"] = ata_ring_lease.to_dict()
    lines = text.splitlines()
    record["bootLogReceipts"] = {
        "termDump": any(line.startswith("[TERM-DUMP]") for line in lines),
        "dumpDone": "[DUMP-DONE]" in text,
        "ataExitSummaries": sum(line.startswith("[ATA] reads=") for line in lines),
        "atapiExitSummaries": sum(line.startswith("[ATAPI-SHARED] reads=") for line in lines),
        "exitRamDumpLine": next((line for line in lines
                                 if line.startswith("[EXIT-RAMDUMP] file=")), None),
    }
    # #3110: was the JIT dispatch fast path live?  OFF means an armed dispatch observer sent
    # every block through the C dispatcher, so the run's timings are not the product's.
    # Recorded, never a verdict (sse2e/fast_path.py, shared with the other runners, #3175).
    record["bootLogReceipts"].update(fast_path.receipts(text, runner="installer"))
    copy_outcome = record.get("copyStageOutcome")
    if copy_outcome not in (None, "completed"):
        # #3245: name a failed copy stage (DRIVER-UPDATE-STALL / COPY-TIMEOUT / UNCLASSIFIED).
        # It must run here, after the stop drain above: the [ATA] exit counters it reads do not
        # exist while the guest is alive. Reporting only -- the raised error and exit code are
        # unchanged, and a classifier fault must not replace the journey's own failure.
        try:
            verdict = install_stall.classify(
                install_stall.collect(artifacts, text or None, str(copy_outcome)))
            record["copyStageVerdict"] = verdict
            LAST_COPY_VERDICT = verdict
            print(install_stall.summary(verdict), file=sys.stderr)
            for line in install_stall.explanation(verdict):
                print(line, file=sys.stderr)
            stage_path = artifacts / "installer-copy-stage-result.json"
            stage = json.loads(stage_path.read_text())
            if isinstance(stage, dict):
                stage["verdict"] = verdict["verdict"]
                stage["verdictReasons"] = verdict["reasons"]
                stage["stallDespiteFix"] = verdict["stallDespiteFix"]
                stage_path.write_text(json.dumps(stage, indent=2) + "\n")
        except Exception as exc:
            print(f"installer copy verdict unavailable: {exc}", file=sys.stderr)
    if INSTALLER_PATCH_CONTEXT is not None:
        # #3245 review: judge the installer patch receipt on every outcome. Recorded here for a
        # failing install too; only _main's PASS points act on it (installer_patch_failure).
        # A fault yields no verdict, which those PASS points treat as a failure to measure.
        LAST_PATCH_RECEIPT = None
        try:
            try:
                launch_text = (artifacts / "installer-launch").read_text(errors="replace")
            except OSError:
                launch_text = None
            receipt = install_patch_receipt.judge(text or None, install_patch_receipt.build_context(
                guest_release=INSTALLER_PATCH_CONTEXT.get("guestRelease"),
                copy_stage_outcome=copy_outcome, launch_text=launch_text,
                environ=os.environ, packaged=bool(INSTALLER_PATCH_CONTEXT.get("packaged")),
                runner="run_native_atapi_install"))
            record["installerPatchReceipt"] = receipt
            LAST_PATCH_RECEIPT = receipt
            print(install_patch_receipt.summary(receipt), file=sys.stderr)
        except Exception as exc:
            record["installerPatchReceipt"] = {"verdict": None, "error": str(exc)}
            print(f"installer patch receipt unavailable: {exc}", file=sys.stderr)
    try:
        run_newworld.write_json_artifact(artifacts / INSTALLER_RUN_EVIDENCE, record)
    except OSError as exc:
        print(f"installer run evidence unavailable: {exc}", file=sys.stderr)
    return record


def bind_installer_ata_ring(
    proc: subprocess.Popen[str], invocation_start: int, expected_binary: Path,
) -> run_newworld.LifecycleLeaseGuard:
    lease_args = dict(invocation_start=invocation_start, expected_binary=expected_binary,
                      expected_label="siliconsheep")
    try:
        identity = run_newworld.wait_for_lifecycle_lease(
            proc, timeout=installer.PACKAGED_BOOT_LOG_TIMEOUT_SECONDS, **lease_args)
    except (OSError, run_newworld.LifecycleLeaseError) as exc:
        # Discovery has no bound run. Keep the nonce-bearing refusal contract
        # that the golden driver uses to associate this refusal with its attempt.
        raise JourneyUnmeasured(f"installer ATA access-ring launch identity: {exc}") from exc
    return run_newworld.LifecycleLeaseGuard(identity, invocation_pid=proc.pid, **lease_args)


def remember_installer_launch(
    artifacts: Path, boot_log: Path, proc: subprocess.Popen[str], *,
    owned_pid=None, ata_access_ring_limit: int | None = None,
    ata_ring_guard: run_newworld.LifecycleLeaseGuard | None = None,
    reader: run_newworld.OutputReader | None = None,
):
    """Register partial custody before checking the explicit arm's required log."""
    global PENDING_INSTALLER_EVIDENCE
    boot_log_pin = None
    ata_ring_lease = None
    if ata_ring_guard is None:
        installer_pid = owned_pid
    else:
        ata_ring_lease = ata_ring_guard.identity
        boot_log_pin = InstallerBootLogPin(boot_log)

        def installer_pid():
            try:
                ata_ring_guard.verify()
            except run_newworld.LifecycleLeaseError as exc:
                boot_log_pin.identity = None
                owner = run_newworld.RelayExitEvidence(proc, reader, ata_ring_guard) if reader else None
                raise InstallerLeaseRefusal(exc, owner) from exc
            except OSError as exc:
                boot_log_pin.identity = None
                raise JourneyUnmeasured(f"installer ATA access-ring launch identity: {exc}") from exc
            return ata_ring_guard.identity.emulator_pid

    PENDING_INSTALLER_EVIDENCE = {"artifacts": artifacts, "boot_log": boot_log, "proc": proc,
                                  "owned_pid": installer_pid,
                                  "ata_access_ring_limit": ata_access_ring_limit,
                                  "ata_ring_lease": ata_ring_lease,
                                  "boot_log_pin": boot_log_pin}
    if boot_log_pin is not None:
        # Even when the log never opens, the pinned lease identifies surviving records.
        installer_pid()
        try:
            boot_log_pin.bind()
        except OSError as exc:
            raise JourneyUnmeasured(f"installer ATA access-ring launch log unavailable: {exc}") from exc
        installer_pid()
    return installer_pid, ata_ring_lease, boot_log_pin


def installer_patch_failure() -> str | None:
    """The named #3245 receipt failure for an otherwise passing install, else None.

    None when no installer launched in this arm, when the verdict passes (OK, EXPECTED-OFF,
    NOT-APPLICABLE), or under the opt-out. A receipt that could not be judged at all fails
    too, unless opted out: an unmeasured check is not a pass.
    """
    if INSTALLER_PATCH_CONTEXT is None:
        return None
    if LAST_PATCH_RECEIPT is None:
        if os.environ.get(install_patch_receipt.OPT_OUT_ENV) == "0":
            return None
        return ("installer patch receipt was not judged (see stderr); "
                f"see {install_patch_receipt.ISSUE}")
    return install_patch_receipt.failure(LAST_PATCH_RECEIPT)


def retain_pending_installer_evidence(error: BaseException | None = None,
                                      returned: int | None = None) -> dict[str, object] | None:
    """Retain the installer rundir if no in-journey path did; called before cleanup (#2524).

    Runs on every exit from _main: an exception anywhere after the installer launched
    (copy-error dialog, copy timeout, harness error) or a return that never reached the
    installer shutdown boundary. Clears the pending record first so it runs at most once.
    """
    global PENDING_INSTALLER_EVIDENCE
    pending, PENDING_INSTALLER_EVIDENCE = PENDING_INSTALLER_EVIDENCE, None
    if pending is None:
        return None
    if error is not None:
        outcome = "error-before-installer-shutdown"
    else:
        outcome = f"returned-before-installer-shutdown (exit={returned})"
    try:
        return retain_installer_run_evidence(
            pending["artifacts"], pending["boot_log"], pending["proc"],
            outcome=outcome, stop_emulator=True, error=error,
            owned_pid=pending.get("owned_pid"),
            ata_access_ring_limit=pending.get("ata_access_ring_limit"),
            ata_ring_lease=pending.get("ata_ring_lease"),
            boot_log_pin=pending.get("boot_log_pin"))
    except Exception as exc:
        print(f"installer run evidence unavailable: {exc}", file=sys.stderr)
        return None
    finally:
        if (pin := pending.get("boot_log_pin")) is not None:
            try:
                pin.close()
            except OSError as exc:
                print(f"installer log pin cleanup unavailable: {exc}", file=sys.stderr)


def run_installer_copy_stage(vnc: Vnc, dump_dir: Path,
                             proc: subprocess.Popen[str], artifacts: Path, *,
                             emulator_pid: int | None = None,
                             boot_log: Path | None = None,
                             source_volume_title: str = "Mac OS 9.2.2",
                             vm_home: Path | None = None,
                             lifecycle: LifecycleObservations | None = None,
                             boot_log_pin: InstallerBootLogPin | None = None) -> dict[str, object]:
    """Run the copy phase and retain its actual budget and termination reason.

    The environment-derived installer constant is already the post-merge value passed by
    the golden-path runner. Recording it here makes a long run's deadline reviewable even
    when the emulator exits before the normal copy-phase receipt can be written.
    """
    # The first no-dialog probe can precede READY. Recheck once at this existing
    # copy-entry boundary, without waiting or backdating to the earlier unknown.
    if lifecycle is not None and boot_log is not None:
        ready_options = {"read_log": boot_log_pin.read_available} if boot_log_pin else {}
        lifecycle.installer_ready(boot_log, vm_home, **ready_options)
    timeout = float(installer.INSTALLER_COPY_TIMEOUT)
    deadline_clock: dict[str, float] = {}
    timeline: dict[str, object] = {
        "schema": "native-installer-copy-timeline/1",
        "deadlineBasis": "host-monotonic-wall",
        "generation": installer_copy_generation(vm_home, emulator_pid),
        "events": [], "lastSemanticState": None,
        "limits": "Host observations; Start submission is not guest consumption; "
                  "UI transition/ticks are not copied-byte progress or completion. "
                  "Generation sampled before entry, not continuous custody. "
                  "Latest semantic sample is memory-only until an event/terminal write; "
                  "abrupt process termination may lose the latest sample.",
    }

    def retain_timeline(event: dict[str, object]) -> None:
        try:
            if lifecycle is not None and event["event"] in {
                    "phase-entry", "Start-action-submitted", "copy-completed"}:
                lifecycle.observe("copy", str(event["event"]), event=event,
                                  generation=timeline["generation"], boot_log=boot_log)
            if event["event"] == "semantic-sample":
                timeline["lastSemanticState"] = event
                return
            events = timeline["events"]
            if len(events) < 32:
                events.append(event)
            else:
                timeline["eventsTruncated"] = True
                if not str(event["event"]).startswith("terminal-"):
                    return
            if str(event["event"]).startswith("terminal-"):
                timeline["terminal"] = event
            (artifacts / "installer-copy-timeline.json").write_text(
                json.dumps(timeline, indent=2) + "\n")
        except Exception as exc:
            # A disk-full or unavailable evidence path must preserve the original
            # guest error, not replace it with a misleading instrumentation error.
            print(f"installer timing receipt unavailable: {exc}", file=sys.stderr)

    def record_deadline(started: float, deadline: float) -> None:
        deadline_clock.update(started=started, deadline=deadline)

    log_options = {"read_boot_log": boot_log_pin.read_required} if boot_log_pin else {}
    try:
        timing = installer.drive_installer(
            vnc, dump_dir, proc, artifacts, timeout=timeout,
            emulator_pid=emulator_pid, boot_log=boot_log,
            source_volume_title=source_volume_title,
            deadline_observer=record_deadline, phase_observer=retain_timeline,
            **log_options,
        )
    except installer.siliconsheep.AcceptanceError as exc:
        observed = time.monotonic()
        started = deadline_clock.get("started", observed)
        deadline = deadline_clock.get("deadline", started + timeout)
        returncode = proc.poll()
        elapsed = max(0.0, observed - started)
        outcome = installer_copy_failure_outcome(
            observed=observed, deadline=deadline, process_returncode=returncode,
        )
        copy_phase_path = artifacts / "installer-copy-phase.json"
        copy_phase = None
        try:
            phase = json.loads(copy_phase_path.read_text())
            if not isinstance(phase, dict):
                raise ValueError("copy-phase receipt must be a JSON object")
            copy_phase = phase
        except FileNotFoundError:
            pass  # No completed phase was retained before this failure.
        except (OSError, ValueError) as receipt_error:
            # A truncated or unreadable optional receipt must not mask the actual
            # guest/input failure. Its absence also cannot certify copy completion.
            print(f"installer copy phase unavailable: {receipt_error}", file=sys.stderr)
        if copy_phase is not None and str(exc).startswith(
                "installer Quit did not hand control back to Finder"):
            outcome = "copy-completed-quit-unconfirmed"
        if str(exc).startswith("installer error dialog during copy"):
            outcome = "installer-error-dialog"
        error = str(exc)
        if error == INSTALLER_COPY_DEADLINE_ERROR:
            # The installer's shared waiter error names a timeout even when this runner
            # observed the child exit earlier. Keep the retained JSON and raised error
            # tied to the same terminal observation, including the ambiguous late case.
            if outcome == "guest-exited-before-copy-deadline":
                error = (f"installer guest exited before copy deadline (exit={returncode}, "
                         f"elapsed={elapsed:.1f}s, timeout={timeout:.1f}s)")
            elif outcome == "copy-deadline-expired":
                suffix = (f"; guest exit={returncode}" if returncode is not None else
                          "; guest still running")
                error = (f"installer copy deadline expired (elapsed={elapsed:.1f}s, "
                         f"timeout={timeout:.1f}s{suffix})")
            elif outcome == "guest-exit-observed-after-copy-deadline":
                error = (f"installer guest exit observed after copy deadline; cause is "
                         f"ambiguous (exit={returncode}, elapsed={elapsed:.1f}s, "
                         f"timeout={timeout:.1f}s)")
        retain_timeline({"event": "terminal-failure", "monotonic": observed,
                         "epoch": time.time(), "outcome": outcome,
                         "guestProcessExitCode": returncode,
                         "deadlineMonotonic": deadline, "error": error})
        try:
            write_installer_copy_stage_result(
                artifacts, outcome=outcome, timeout=timeout, started=started,
                deadline=deadline, observed=observed, process_returncode=returncode,
                error=error, copy_phase=copy_phase,
            )
        except OSError as receipt_error:
            print(f"installer copy result unavailable: {receipt_error}", file=sys.stderr)

        if str(exc) == INSTALLER_COPY_DEADLINE_ERROR and error != str(exc):
            raise JourneyError(error) from exc
        raise

    except Exception as exc:
        # Unexpected host/input errors keep their original exception identity too.
        try:
            retain_timeline({"event": "terminal-host-error", "monotonic": time.monotonic(),
                             "epoch": time.time(), "error": str(exc),
                             "guestProcessExitCode": proc.poll(),
                             "deadlineMonotonic": deadline_clock.get("deadline")})
        except Exception:
            pass
        raise

    observed = time.monotonic()
    started = deadline_clock["started"]
    deadline = deadline_clock["deadline"]
    timing = {
        **timing,
        "deadlineBasis": "host-monotonic-wall",
        "effectiveTimeoutSeconds": timeout,
        "startedMonotonic": started,
        "deadlineMonotonic": deadline,
        "observedMonotonic": observed,
    }
    retain_timeline({"event": "terminal-success", "monotonic": observed,
                     "epoch": time.time(), "outcome": "completed",
                     "deadlineMonotonic": deadline})
    # drive_installer writes this phase file before returning. Rewrite it with the exact
    # environment-derived budget so the normal success artifact and failure receipt agree.
    (artifacts / "installer-copy-phase.json").write_text(
        json.dumps(timing, indent=2) + "\n"
    )
    write_installer_copy_stage_result(
        artifacts, outcome="completed", timeout=timeout, started=started,
        deadline=deadline,
        observed=observed, process_returncode=proc.poll(), copy_phase=timing,
    )
    return timing


class JourneyError(RuntimeError):
    pass


class JourneyInconclusive(JourneyError):
    pass


class InstallerLeaseRefusal(RuntimeError):
    """Keep the lease verdict through installer boundaries that translate JourneyError."""

    def __init__(self, exc: run_newworld.LifecycleLeaseError,
                 owner: run_newworld.RelayExitEvidence | None):
        self.record = session.classify_lease_refusal(owner, exc)
        reason = self.record["reason"]
        if self.record["verdict"] == "FAIL":
            reason = f"{reason} ({session.format_slot_outcome(self.record['slot_outcome'])})"
        else:
            reason = f"installer ATA access-ring launch identity: {reason}"
        super().__init__(reason)


class JourneyUnmeasured(JourneyError):
    """A boundary whose shutdown wait ended UNMEASURED: load-confounded (#2502).

    The guest was still making in-band shutdown progress at the hard cap on a host above the
    load threshold, so the timing bound did not measure the guest. It is not a PASS: the
    journey stops here and exits UNMEASURED_EXIT, and the golden driver reports it as
    `GOLDEN-PATH: UNMEASURED load-confounded-shutdown`. Every other timeout stays a FAIL.
    """


# Exit status for JourneyUnmeasured; 3 is FAIL and 4 INCONCLUSIVE in this runner.
UNMEASURED_EXIT = 5
# The golden driver passes these so an UNMEASURED exit can be told apart from any other
# nonzero status for THIS attempt (same contract as its host-lock refusal file, #2501).
REFUSAL_FILE_ENV = "NS_GOLDEN_HOST_REFUSAL_FILE"
REFUSAL_NONCE_ENV = "NS_GOLDEN_HOST_REFUSAL_NONCE"
LOAD_REFUSAL_STATE = "load-confounded-shutdown"


def write_unmeasured_refusal(detail: str, env: dict[str, str] | None = None) -> bool:
    """Publish the in-band UNMEASURED refusal for the golden driver, if it asked for one."""
    env = os.environ if env is None else env
    path, nonce = env.get(REFUSAL_FILE_ENV), env.get(REFUSAL_NONCE_ENV)
    if not path or not nonce:
        return False
    run_newworld.write_json_artifact(Path(path), {
        "nonce": nonce, "state": LOAD_REFUSAL_STATE, "detail": detail,
    })
    return True


@dataclass(frozen=True)
class GuestRelease:
    name: str
    asset: str
    iso_sha256: str | None
    sysv: str
    source_volume: str
    installer_window: str
    installer_profile: str
    first_boot_assistant: bool


GUEST_RELEASES = {
    "922": GuestRelease(
        name="Mac OS 9.2.2", asset="iso-922", iso_sha256=None,
        sysv="0922", source_volume="Mac OS 9.2.2",
        installer_window="Install Macintosh Software",
        installer_profile="newworld-native-atapi-922", first_boot_assistant=True,
    ),
    "921": GuestRelease(
        name="Mac OS 9.2.1", asset="iso-921",
        iso_sha256="279d29d84366c13ea3f3a808f82b306f109d85681d27c60a4c4c0109f87d00d0",
        sysv="0921", source_volume="Mac OS 9.2.1",
        installer_window="Install Mac OS 9.2.1",
        installer_profile="newworld-native-atapi-921", first_boot_assistant=False,
    ),
}


def guest_release(name: str) -> GuestRelease:
    try:
        return GUEST_RELEASES[name]
    except KeyError as exc:
        raise JourneyError(f"unsupported native installer guest release: {name}") from exc


def native_install_witness(native: native_nvram.LaunchInputs | None, installer_log: Path,
                           target_log: Path) -> dict:
    """Both boots must show the engine admitting the device; the stopped Store must be valid.

    `unproven` (missing line or unreadable Store) downgrades a PASS to INCONCLUSIVE; a
    readable Store with no valid bank is a product failure and raises JourneyError.
    """
    if native is None:
        return {"mode": "off"}
    record: dict = native.record()
    reasons = []
    for name, path in (("installer", installer_log), ("target", target_log)):
        try:
            text = path.read_text(errors="replace")
        except OSError as exc:
            text = ""
            reasons.append(f"{name} boot log unreadable: {exc}")
        record[name] = native_nvram.witness(text, native.mode)
        if not record[name]["ok"]:
            reasons.append(f"{name}: {record[name]['reason']}")
    record["store"] = native_nvram.store_witness(native)
    if not record["store"]["ok"]:
        if record["store"]["readable"]:
            raise JourneyError(f"native NVRAM: {record['store']['reason']}")
        reasons.append(record["store"]["reason"])
    if reasons:
        record["unproven"] = reasons
    return record


def resolve_native_install_arm(rom: str, native: str, guest_name: str,
                               packaged: bool) -> tuple[str, str]:
    """Resolve (--rom, --native-nvram) together; `auto` follows the product install path.

    Technical: the native NVRAM engine admits only the exact v02.28 ROM, and SheepStation
    installs 9.2.2 with the media's own v02.28 ROM and the device on (#2759). So a 9.2.2
    non-packaged run with nothing pinned resolves to v02.28 + on; any other pairing (9.2.1,
    an explicit v02.27, NATIVE_NVRAM=off) keeps the previous default of v02.27 + off.
    Packaged runs never take a device from here: the app creates and owns it.
    Plain terms: the default install now looks like a real user's; old arms stay reachable.
    """
    if packaged:
        if native == "on":
            raise ValueError("--native-nvram on is for non-packaged runs; the app owns its device")
        return "v02.27", "off"
    if rom == "auto":
        rom = "v02.28" if guest_name == "922" and native != "off" else "v02.27"
    eligible = guest_name == "922" and rom == "v02.28"
    if native == "auto":
        native = "on" if eligible else "off"
    elif native == "on" and not eligible:
        raise ValueError("--native-nvram on needs --guest-release 922 with the v02.28 ROM")
    return rom, native


def installer_launch_config(guest_name: str, rom: str) -> tuple[str, Path]:
    """Return (installer profile, prefs template) for a non-packaged boot on `rom`.

    The prefs template is shared by the installer boot and the target boot, so both
    run on one ROM; a split pairing would make the target boot certify a different
    arm from the install it follows.
    """
    guest = guest_release(guest_name)
    try:
        profile, prefs = INSTALLER_ROMS[rom]
    except KeyError as exc:
        raise JourneyError(f"unsupported native installer ROM: {rom}") from exc
    if profile is not None and guest_name != "922":
        raise JourneyError(f"ROM {rom} is offered only for Mac OS 9.2.2")
    return (profile or guest.installer_profile), prefs


def validate_source_iso(iso: Path, guest: GuestRelease) -> str:
    actual = sha256(iso)
    if guest.iso_sha256 is not None and actual != guest.iso_sha256:
        raise JourneyError(
            f"{guest.name} installer ISO identity mismatch: {actual}"
        )
    return actual


SHADOW_SUMMARY_RE = re.compile(
    r"\[JIT-INVALIDATION-SHADOW\] summary=PASS calls=(\d+) "
    r"block_identities=(\d+) chain_identities=(\d+) generations=(\d+)->(\d+)"
)
MMIO_SITE_SUMMARY_RE = re.compile(
    r"^\[MMIO-SITE-CENSUS\] gen=(\d+) reason=(\w+) site=(0x[0-9a-f]+) "
    r"op=(read|write) width=(\d+) total=(\d+) mmio=(\d+) raw=(\d+) "
    r"(?:unregistered=(\d+) )?distinct=(\d+) overflow=(\d+)$",
    re.MULTILINE,
)
MMIO_SITE_EA_RE = re.compile(
    r"^\[MMIO-SITE-EA\] gen=(\d+) site=(0x[0-9a-f]+) ea=(0x[0-9a-f]+) "
    r"hits=(\d+) device=([^ ]+) offset=(0x[0-9a-f]+)$",
    re.MULTILINE,
)
MMIO_SITE_DIRECT_SUMMARY_RE = re.compile(
    r"^\[MMIO-SITE-DIRECT\] summary gen=(\d+) reason=(\w+) armed=(\d+) "
    r"hits=(\d+) misses=(\d+)$",
    re.MULTILINE,
)


def parse_invalidation_shadow_summary(boot_log: Path) -> dict[str, int]:
    match = SHADOW_SUMMARY_RE.search(boot_log.read_text(errors="replace"))
    if match is None or int(match.group(1)) == 0:
        raise JourneyError(
            "installer invalidation shadow audit lacked a positive PASS summary"
        )
    names = (
        "calls",
        "blockIdentities",
        "chainIdentities",
        "generationFirst",
        "generationLast",
    )
    return dict(zip(names, (int(value) for value in match.groups()), strict=True))


def parse_mmio_site_census(boot_log: Path) -> dict[str, object]:
    text = boot_log.read_text(errors="replace")
    if "[MMIO-SITE-CENSUS] armed" not in text:
        raise JourneyError("installer MMIO site census was requested but never armed")
    sites: dict[tuple[int, str], dict[str, object]] = {}
    for match in MMIO_SITE_SUMMARY_RE.finditer(text):
        generation, reason, site, op, width, total, mmio, raw, unregistered, \
            distinct, overflow = match.groups()
        key = (int(generation), site)
        if key in sites:
            raise JourneyError(f"duplicate MMIO site census summary for {key}")
        counts = tuple(int(value) for value in (
            total, mmio, raw, unregistered or 0, distinct, overflow,
        ))
        if counts[0] != counts[1] + counts[2] + counts[3] or counts[4] > 32:
            raise JourneyError(f"inconsistent MMIO site census summary for {key}")
        sites[key] = {
            "reason": reason,
            "op": op,
            "width": int(width),
            "total": counts[0],
            "mmio": counts[1],
            "raw": counts[2],
            "unregistered": counts[3],
            "distinct": counts[4],
            "overflow": counts[5],
            "addresses": [],
        }
    if not sites:
        raise JourneyError("installer MMIO site census had no site summaries")
    for match in MMIO_SITE_EA_RE.finditer(text):
        generation, site, ea, hits, device, offset = match.groups()
        key = (int(generation), site)
        if key not in sites:
            raise JourneyError(f"MMIO site EA row lacked summary for {key}")
        if any(address["ea"] == ea for address in sites[key]["addresses"]):
            raise JourneyError(f"duplicate MMIO site EA row for {key}: {ea}")
        sites[key]["addresses"].append({
            "ea": ea,
            "hits": int(hits),
            "device": device,
            "offset": offset,
        })
    ata_data_sites = []
    overflow_sites = 0
    mixed_sites = 0
    unregistered_sites = 0
    for (generation, site), row in sites.items():
        addresses = row["addresses"]
        if len(addresses) != row["distinct"]:
            raise JourneyError(f"MMIO site census address rows incomplete for {(generation, site)}")
        if sum(address["hits"] for address in addresses) + row["overflow"] != row["total"]:
            raise JourneyError(f"MMIO site census hit accounting disagrees for {(generation, site)}")
        if row["overflow"]:
            overflow_sites += 1
        if row["mmio"] and row["raw"]:
            mixed_sites += 1
        if row["unregistered"]:
            unregistered_sites += 1
        ata_addresses = [
            address for address in addresses
            if address["device"] == "dev-ata" and address["offset"] == "0x00000000"
        ]
        if ata_addresses:
            ata_data_sites.append({
                "generation": generation,
                "site": site,
                "op": row["op"],
                "width": row["width"],
                "dataHits": sum(address["hits"] for address in ata_addresses),
                "totalHits": row["total"],
                "monomorphic": len(addresses) == 1 and row["raw"] == 0 and
                               row["unregistered"] == 0 and row["overflow"] == 0,
                "overflow": row["overflow"],
            })
    if not ata_data_sites:
        raise JourneyError("installer MMIO site census found no exact ATA data-port site")
    return {
        "summary": "PASS",
        "timingClaim": False,
        "siteGenerations": len(sites),
        "overflowSites": overflow_sites,
        "mixedMmioRawSites": mixed_sites,
        "unregisteredTrapSites": unregistered_sites,
        "ataDataSites": ata_data_sites,
    }


def parse_mmio_site_direct(boot_log: Path) -> dict[str, object]:
    text = boot_log.read_text(errors="replace")
    if "[MMIO-SITE-DIRECT] guarded ATA Data treatment enabled" not in text:
        raise JourneyError("installer MMIO direct treatment was requested but never enabled")
    generations: dict[int, dict[str, object]] = {}
    for match in MMIO_SITE_DIRECT_SUMMARY_RE.finditer(text):
        generation, reason, armed, hits, misses = match.groups()
        key = int(generation)
        if key in generations:
            raise JourneyError(f"duplicate MMIO direct summary for generation {key}")
        generations[key] = {
            "reason": reason,
            "armed": int(armed),
            "hits": int(hits),
            "misses": int(misses),
        }
    total_hits = sum(row["hits"] for row in generations.values())
    total_armed = sum(row["armed"] for row in generations.values())
    if not generations or total_hits == 0 or total_armed == 0:
        raise JourneyError("installer MMIO direct treatment lacked positive reach")
    return {
        "summary": "PASS",
        "timingClaim": False,
        "generations": generations,
        "armedSiteGenerations": total_armed,
        "hits": total_hits,
        "misses": sum(row["misses"] for row in generations.values()),
    }


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def authenticate_921_drive_selection(before_png: Path, after_png: Path,
                                     before_snap, after_snap, *,
                                     require_calibrated_digest: bool = True
                                     ) -> dict[str, object]:
    """Bind the calibrated 9.2.1 ATA-row transition to live Initialize state."""
    before_window, after_window = before_snap.front_window(), after_snap.front_window()
    expected = (162, 82, 477, 310)
    for label, snap, window in (("before", before_snap, before_window),
                                ("after", after_snap, after_window)):
        screen = snap.raw.get("screen", {})
        bounds = (() if window is None else (
            window.content_bounds.left, window.content_bounds.top,
            window.content_bounds.right, window.content_bounds.bottom))
        if (screen.get("width"), screen.get("height")) != (640, 480) or bounds != expected:
            raise JourneyInconclusive(
                f"9.2.1 Drive Setup {label} frame is outside calibrated geometry")
    buttons = [item for item in after_window.items
               if item.type == "button" and item.text == "Initialize…"]
    if len(buttons) != 1 or buttons[0].actionable is not True:
        raise JourneyInconclusive(
            "9.2.1 target transition lacks one live actionable Initialize button")
    with Image.open(before_png) as source:
        before = source.convert("RGB")
    with Image.open(after_png) as source:
        after = source.convert("RGB")
    if before.size != (640, 480) or after.size != before.size:
        raise JourneyInconclusive(
            "9.2.1 Drive Setup screenshots lack calibrated 640x480 pixels")

    def dark_fraction(image, box):
        pixels = list(image.crop(box).get_flattened_data())
        return sum(max(pixel) < 80 for pixel in pixels) / len(pixels)

    # Exact 9.2.1 calibration from the retained live inspection: the second
    # list row is the separate `<not initialized>` ATA disk. It changes from a
    # white row to a black selection bar, while the explanation pane changes
    # and the live ControlRecord makes Initialize actionable.
    row_box = (175, 148, 451, 159)
    explanation_box = (174, 212, 465, 264)
    before_dark = dark_fraction(before, row_box)
    after_dark = dark_fraction(after, row_box)
    explanation_rms = max(ImageStat.Stat(ImageChops.difference(
        before.crop(explanation_box), after.crop(explanation_box))).rms)
    row_sha = hashlib.sha256(after.crop(row_box).tobytes()).hexdigest()
    status_sha = hashlib.sha256(after.crop(explanation_box).tobytes()).hexdigest()
    if require_calibrated_digest and (
            row_sha != "0cc1d7ae610e5f6874bf4e9254124716d08ff02be1be29374dbe6a16dc87550e" or
            status_sha != "d2deeab73b2c90520a0ae0bb5b41781165ad3db0e3c4d7f6d792ae4d7ba154bb"):
        raise JourneyInconclusive(
            "9.2.1 Drive Setup row/status crops differ from the retained live calibration")
    if before_dark >= 0.20 or after_dark <= 0.70 or explanation_rms <= 10.0:
        raise JourneyInconclusive(
            "9.2.1 Drive Setup target-selection pixels do not match the calibrated transition")
    return {
        "verdict": "PASS",
        "calibration": "Mac OS 9.2.1 Drive Setup at 640x480",
        "row": "second <not initialized> ATA row",
        "rowBox": list(row_box),
        "beforeDarkFraction": before_dark,
        "afterDarkFraction": after_dark,
        "explanationBox": list(explanation_box),
        "explanationRms": explanation_rms,
        "rowSha256": row_sha,
        "statusSha256": status_sha,
        "calibratedStatus": "This disk can be initialized.",
        "initializeActionable": True,
    }


def authenticate_921_source_control(source_png: Path, source_snap) -> dict[str, object]:
    """Require reversible Up to select the source row and disable Initialize."""
    window = source_snap.front_window()
    screen = source_snap.raw.get("screen", {})
    bounds = (() if window is None else (
        window.content_bounds.left, window.content_bounds.top,
        window.content_bounds.right, window.content_bounds.bottom))
    if (screen.get("width"), screen.get("height")) != (640, 480) or \
            bounds != (162, 82, 477, 310):
        raise JourneyInconclusive("9.2.1 reversible Up frame is outside calibrated geometry")
    buttons = [item for item in window.items
               if item.type == "button" and item.text == "Initialize…"]
    if len(buttons) != 1 or buttons[0].actionable is not False:
        raise JourneyInconclusive(
            "9.2.1 reversible Up did not semantically disable Initialize")
    with Image.open(source_png) as handle:
        image = handle.convert("RGB")
    if image.size != (640, 480):
        raise JourneyInconclusive("9.2.1 reversible Up screenshot has wrong geometry")

    def dark(box):
        pixels = list(image.crop(box).get_flattened_data())
        return sum(max(pixel) < 80 for pixel in pixels) / len(pixels)

    source_box, target_box = (175, 137, 451, 148), (175, 148, 451, 159)
    source_dark, target_dark = dark(source_box), dark(target_box)
    if source_dark <= 0.70 or target_dark >= 0.20:
        raise JourneyInconclusive(
            "9.2.1 reversible Up did not swap highlight to the source row")
    return {"verdict": "PASS", "sourceRowBox": list(source_box),
            "targetRowBox": list(target_box), "sourceDarkFraction": source_dark,
            "targetDarkFraction": target_dark, "initializeActionable": False}


def fresh_work_dir(requested: Path | None) -> Path:
    """Create a journey-owned directory without ever adopting prior state."""
    if requested is None:
        return Path(tempfile.mkdtemp(prefix="native-atapi-install-e2e-"))
    requested.mkdir(parents=True, exist_ok=False)
    return requested


def immutable_file_identity(path: Path) -> dict[str, object]:
    """Hash one resolved regular file through a stable descriptor."""
    resolved = path.resolve()
    fd = os.open(resolved, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    try:
        before = os.fstat(fd)
        digest = hashlib.sha256()
        offset = 0
        while offset < before.st_size:
            chunk = os.pread(fd, min(1 << 20, before.st_size - offset), offset)
            if not chunk:
                raise JourneyError("prepared target truncated during identity read")
            digest.update(chunk)
            offset += len(chunk)
        after = os.fstat(fd)
        fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns")
        if any(getattr(before, field) != getattr(after, field) for field in fields):
            raise JourneyError("prepared target changed during identity read")
        return {"path": str(resolved), "sha256": digest.hexdigest(),
                "dev": after.st_dev, "ino": after.st_ino, "size": after.st_size,
                "mtimeNs": after.st_mtime_ns}
    finally:
        os.close(fd)


def immutable_file_snapshot(path: Path) -> tuple[dict[str, object], bytes]:
    """Read and identify one small evidence file through the same stable descriptor."""
    resolved = path.resolve()
    fd = os.open(resolved, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    try:
        before = os.fstat(fd)
        chunks, offset = [], 0
        while offset < before.st_size:
            chunk = os.pread(fd, min(1 << 20, before.st_size - offset), offset)
            if not chunk:
                raise JourneyError("evidence file truncated during snapshot")
            chunks.append(chunk)
            offset += len(chunk)
        after = os.fstat(fd)
        fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns")
        if any(getattr(before, field) != getattr(after, field) for field in fields):
            raise JourneyError("evidence file changed during snapshot")
        data = b"".join(chunks)
        return ({"path": str(resolved), "sha256": hashlib.sha256(data).hexdigest(),
                 "dev": after.st_dev, "ino": after.st_ino, "size": after.st_size,
                 "mtimeNs": after.st_mtime_ns}, data)
    finally:
        os.close(fd)


def clone_prepared_target(source: Path, destination: Path) -> dict[str, object]:
    """Make a fresh APFS COW clone and bind its initial identity to the source."""
    source = source.resolve()
    if not source.is_file() or destination.exists():
        raise JourneyError("prepared target must be a file and clone destination must be absent")
    source_identity = immutable_file_identity(source)
    subprocess.run(["cp", "-c", str(source), str(destination)], check=True)
    source_post = immutable_file_identity(source)
    clone_identity = immutable_file_identity(destination)
    if source_post != source_identity or source_identity["sha256"] != clone_identity["sha256"] or \
            (source_identity["dev"], source_identity["ino"]) == \
            (clone_identity["dev"], clone_identity["ino"]):
        raise JourneyError("prepared target clone lacks equal content and distinct file identity")
    return {"sourcePath": source_identity["path"],
            "sourceSha256": source_identity["sha256"],
            "sourceDev": source_identity["dev"], "sourceIno": source_identity["ino"],
            "sourceSize": source_identity["size"], "sourceMtimeNs": source_identity["mtimeNs"],
            "clonePath": clone_identity["path"], "cloneSha256": clone_identity["sha256"],
            "cloneDev": clone_identity["dev"], "cloneIno": clone_identity["ino"],
            "cloneSize": clone_identity["size"], "cloneMtimeNs": clone_identity["mtimeNs"]}


def validate_no_target_control_receipt(path: Path, guest: GuestRelease) -> dict[str, object]:
    try:
        receipt = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise JourneyError(f"cannot read no-target control receipt: {exc}") from exc
    select_controls = receipt.get("destinationControl", {}).get("selectControls", [])
    valid = (
        receipt.get("verdict") == "PASS" and
        receipt.get("scope") == "installer-destination-no-target-control" and
        receipt.get("guestRelease") == "921" and
        receipt.get("source", {}).get("sha256") == guest.iso_sha256 and
        receipt.get("source", {}).get("unchanged") is True and
        receipt.get("bootSelection", {}).get("path") ==
        "/pci/mac-io/ata-3/atapi-disk@0:9" and
        receipt.get("secondaryAtaTarget", {}).get("absenceVerdict") == "PASS" and
        receipt.get("secondaryAtaTarget", {}).get("slaveBackendMarkers") == [] and
        receipt.get("destinationControl", {}).get("selectActionsPerformed") == 0 and
        not any(item.get("actionable") is True for item in select_controls)
    )
    if not valid:
        raise JourneyError("no-target control receipt does not satisfy after-Select admission")
    return receipt


def validate_after_select_receipt(path: Path, guest: GuestRelease) -> dict[str, object]:
    try:
        receipt = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise JourneyError(f"cannot read after-Select receipt: {exc}") from exc
    after_select = receipt.get("installerNextState", {}).get("afterSelect", {})
    if not (receipt.get("verdict") == "PASS" and
            receipt.get("scope") == "installer-after-select-inspection" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == guest.iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            after_select.get("consecutiveIdenticalSignatures") is True and
            after_select.get("modal") is False and
            after_select.get("installerMenuIdentity") is True and
            after_select.get("actionsAfterCapture") == []):
        raise JourneyError("after-Select receipt does not satisfy after-Info admission")
    return receipt


def validate_after_info_receipt(path: Path, guest: GuestRelease) -> dict[str, object]:
    try:
        receipt = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise JourneyError(f"cannot read after-Info receipt: {exc}") from exc
    after_info = receipt.get("installerNextState", {}).get("afterInfo", {})
    if not (receipt.get("verdict") == "PASS" and
            receipt.get("scope") == "installer-after-info-inspection" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == guest.iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            after_info.get("postSignaturesAgree") is True and
            after_info.get("postCropHashesAgree") is True and
            after_info.get("postCropDiffersFromImportantInformation") is True and
            after_info.get("continueActions") == 1 and
            after_info.get("licenseActions") == 0 and
            after_info.get("actionsAfterCapture") == []):
        raise JourneyError("after-Info receipt does not satisfy license-decision admission")
    return receipt


def recent_modal_app_event(boot_log: Path, snapshot,
                           *, expected_app: str = "Mac OS Install", expected_modal: int = 1,
                           max_age_ticks: int = 120) -> dict[str, object] | None:
    """Corroborate a UIDUMP dialog with the emulator's bounded front-app event."""
    front = snapshot.front_window()
    snapshot_ticks = snapshot.raw.get("ticks")
    if front is None or not isinstance(snapshot_ticks, int):
        return None
    pattern = re.compile(
        r"^\[APP\] frontApp='([^']*)' modal=(\d+) win=(0x[0-9a-fA-F]+) "
        r"title='([^']*)' ticks=(\d+)$")
    matches = []
    for line in boot_log.read_text(errors="replace").splitlines():
        match = pattern.match(line)
        if match:
            matches.append({"frontApp": match.group(1), "modal": int(match.group(2)),
                            "window": match.group(3).lower(), "title": match.group(4),
                            "ticks": int(match.group(5)), "line": line})
    if not matches:
        return None
    front_ptr = vm_gate.window_ptr(snapshot, front)
    if front_ptr is None:
        return None
    front_ptr = front_ptr.lower()
    eligible = [candidate for candidate in matches
                if candidate["ticks"] <= snapshot_ticks]
    if not eligible:
        return None
    event = eligible[-1]
    try:
        same_window = int(event["window"], 16) == int(front_ptr, 16)
    except ValueError:
        same_window = False
    age = snapshot_ticks - event["ticks"]
    if not (event["frontApp"] == expected_app and
            event["modal"] == expected_modal and same_window and
            age <= max_age_ticks):
        return None
    return {**event, "expectedModal": expected_modal,
            "snapshotTicks": snapshot_ticks, "ageTicks": age,
            "maxAgeTicks": max_age_ticks}


def classify_post_info_sample(snapshot, *, installer_title: str, source_title: str,
                              finder_event: dict[str, object] | None) -> str:
    """Classify only the banked installer state or one exact Finder switch tuple."""
    destructive = [item.text for window in snapshot.windows if window.visible
                   for item in window.items if item.actionable is True and any(
                       token in (item.text or "").casefold() for token in
                       ("install", "start", "update", "erase", "initialize", "agree",
                        "disagree"))]
    if snapshot.modal_active or destructive:
        return "fatal"
    front = snapshot.front_window()
    if front is None:
        return "fatal"
    menu_titles = ([menu.title for menu in snapshot.menu_bar.menus]
                   if snapshot.menu_bar is not None else [])
    menu_items = ([item.text for menu in snapshot.menu_bar.menus for item in menu.items]
                  if snapshot.menu_bar is not None else [])
    installer_menu = ("About Mac OS Install..." in menu_items and
                      "Hide Mac OS Install" in menu_items and
                      "Mac OS Install" in menu_items)
    if (front.title == installer_title and front.active and front.visible and
            not front.is_dialog and installer_menu):
        buttons = [(item.text, item.enabled, item.actionable,
                    item.live_state, item.hidden)
                   for item in front.items if item.type == "button"]
        return "good" if buttons == [
            ("Save...", True, True, "live", False),
            ("Print...", False, False, "live", False),
            ("Go Back", True, True, "live", False),
            ("Continue", True, True, "live", False)] else "fatal"
    visible = [(window.title, window.active, window.visible, window.is_dialog)
               for window in snapshot.windows if window.visible]
    menus = snapshot.menu_bar.menus if snapshot.menu_bar is not None else []
    opaque_menu_items = ([(item.index, item.text, item.enabled)
                          for item in menus[7].items] if len(menus) == 8 else [])
    # Finder's eighth process menu has stable identity and contents, but its title
    # bytes vary with a guest-side decoded process name.  Bind every semantic field
    # and retain the raw title in the UIDUMP; treating those opaque bytes as identity
    # misclassifies the same measured Finder switch across otherwise identical boots.
    exact_finder_menu = (
        len(menus) == 8 and menu_titles[:7] ==
            ["\uf8ff", "File", "Edit", "View", "Window", "Special", "Help"] and
        menus[7].id == -16489 and menus[7].enabled and
        opaque_menu_items == [
            (1, "Hide Mac OS Install", True),
            (2, "Hide Others", True),
            (3, "Show All", False),
            (4, "-", True),
            (5, "Finder", True),
            (6, "Mac OS Install", True)] and
        "About This Computer" in menu_items)
    exact_finder = (snapshot.front_index == 0 and exact_finder_menu and
                    visible == [(source_title, False, True, False),
                                ("Desktop", False, True, False)] and
                    (front.content_bounds.left, front.content_bounds.top,
                     front.content_bounds.right, front.content_bounds.bottom) ==
                        (8, 46, 396, 277) and
                    (front.struct_bounds.left, front.struct_bounds.top,
                     front.struct_bounds.right, front.struct_bounds.bottom) ==
                        (2, 24, 403, 284) and
                    finder_event is not None and
                    finder_event.get("frontApp") == "Finder")
    return "transient" if exact_finder else "fatal"


def advance_post_info_convergence(state: dict[str, object], *, classification: str,
                                  nonce: object, ticks: object, signature: object,
                                  elapsed: float, transient_metadata: dict[str, object] | None,
                                  max_transients: int = 1,
                                  transient_deadline: float = 2.0) -> bool:
    """Advance two-frame convergence; a measured switch always resets progress."""
    if classification == "fatal":
        raise JourneyInconclusive("post-Info sample is outside the measured state set")
    if classification == "transient":
        transients = state.setdefault("transients", [])
        if elapsed > transient_deadline or len(transients) >= max_transients:
            raise JourneyInconclusive("post-Info Finder transient exceeded its bounded allowance")
        transients.append(transient_metadata)
        state["stable"] = []
        state["previous"] = None
        return False
    fresh = (isinstance(nonce, str) and bool(nonce) and isinstance(ticks, int) and
             not isinstance(ticks, bool))
    stable = state.get("stable", [])
    if (fresh and state.get("previous") == signature and stable and
            nonce != stable[-1][0] and ticks > stable[-1][1]):
        stable.append((nonce, ticks, signature))
        state["stable"] = stable
        return True
    state["stable"] = [(nonce, ticks, signature)] if fresh else []
    state["previous"] = signature if fresh else None
    return False


def validate_license_decision_receipt(path: Path, guest: GuestRelease) -> dict[str, object]:
    try:
        receipt = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise JourneyError(f"cannot read license-decision receipt: {exc}") from exc
    frontier = receipt.get("licenseDecisionFrontier", {})
    methods = frontier.get("modalMethods", {})
    event = methods.get("bootLogAppEvent") or {}
    try:
        pointer_correlated = (int(methods.get("frontWindow", {}).get("ptr"), 16) ==
                              int(event.get("window"), 16))
    except (TypeError, ValueError):
        pointer_correlated = False
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-license-decision-frontier" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == guest.iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            frontier.get("verdict") == "VERIFIED" and
            frontier.get("controls") == [["Agree", True, "live", False],
                                         ["Disagree", True, "live", False]] and
            frontier.get("consecutiveIdenticalState") is True and
            frontier.get("cropHashes") == {
                "header": "f20ac6806fa155dcb1e5cb1eb7786ced275e4749f469b3c913023f4785e580a0",
                "page": "7ddcbdd6252d7ae3b489a75a229f05ea31743636f9b4a06e0b79f7201f16196c"} and
            frontier.get("licenseContinueActions") == 1 and
            frontier.get("agreeActions") == 0 and frontier.get("disagreeActions") == 0 and
            methods.get("aggregateModalActive") is False and
            methods.get("nestedCorroboration") is True and
            methods.get("observerDisagreement") is True and
            methods.get("frontWindow", {}).get("blankTitleDialogActiveVisible") is True and
            methods.get("backgroundInstallerDisabled") is True and
            event.get("frontApp") == "Mac OS Install" and event.get("modal") == 1 and
            pointer_correlated and
            isinstance(event.get("ageTicks"), int) and 0 <= event["ageTicks"] <= 120):
        raise JourneyError("license-decision receipt does not satisfy after-Agree admission")
    baseline = receipt.get("usbBaselineEvidence") or {}
    try:
        owned_path = Path(baseline["ownedPath"]).resolve()
        owned_identity = baseline["ownedIdentity"]
    except (KeyError, TypeError) as exc:
        raise JourneyError("license-decision receipt lacks durable USB baseline") from exc
    if (owned_path.parent != path.resolve().parent or
            owned_path.name != "license-decision-usb-baseline.log" or
            baseline.get("ownedSha256") != owned_identity.get("sha256") or
            baseline.get("parsedTuple") != EXACT_ZERO_ACTION_USB or
            baseline.get("zeroActionLedger") != {
                "agree": 0, "disagree": 0, "startOrInstall": 0, "retries": 0}):
        raise JourneyError("license-decision durable USB baseline contract differs")
    validation = validate_owned_usb_baseline(
        owned_path, owned_identity, EXACT_ZERO_ACTION_USB)
    if validation["status"] != "VERIFIED":
        raise JourneyError("license-decision durable USB baseline is invalid")
    return receipt


def parse_usb_button_transitions(text: str) -> dict[str, int]:
    matches = re.findall(
        r"^\[USB-HID\].*button-transitions=\{in=(\d+) out=(\d+) "
        r"coalesced=(\d+) overflow=(\d+)\} host=\{selected=(\d+) "
        r"motion=(\d+) buttons=(\d+) lock-failures=(\d+)\}$", text, re.MULTILINE)
    if len(matches) != 1:
        raise JourneyError("expected exactly one final USB HID transition summary")
    values = tuple(map(int, matches[0]))
    return dict(zip(("in", "out", "coalesced", "overflow", "hostSelected",
                     "hostMotion", "hostButtons", "hostLockFailures"), values))


EXACT_ZERO_ACTION_USB = {
    "in": 8, "out": 8, "coalesced": 0, "overflow": 0,
    "hostSelected": 1, "hostMotion": 12, "hostButtons": 8,
    "hostLockFailures": 0}


def write_owned_usb_baseline(source_bytes: bytes, destination: Path) -> dict[str, object]:
    with destination.open("xb") as owned:
        owned.write(source_bytes)
        owned.flush()
        os.fsync(owned.fileno())
    identity = immutable_file_identity(destination)
    parsed = parse_usb_button_transitions(source_bytes.decode(errors="replace"))
    if parsed != EXACT_ZERO_ACTION_USB:
        raise JourneyError("license-decision USB baseline is not exact zero-action state")
    return {"ownedPath": str(destination.resolve()), "ownedIdentity": identity,
            "ownedSha256": identity["sha256"], "parsedTuple": parsed,
            "zeroActionLedger": {"agree": 0, "disagree": 0,
                                 "startOrInstall": 0, "retries": 0}}


def produce_license_decision_usb_evidence(boot_log: Path,
                                          artifacts: Path) -> dict[str, object]:
    source_identity, source_bytes = immutable_file_snapshot(boot_log)
    evidence = write_owned_usb_baseline(
        source_bytes, artifacts / "license-decision-usb-baseline.log")
    evidence["originalBootLog"] = str(boot_log.resolve())
    evidence["originalIdentity"] = source_identity
    evidence["originalSha256"] = source_identity["sha256"]
    return evidence


def validate_owned_usb_baseline(path: Path, expected_identity: dict[str, object],
                                expected_tuple: dict[str, int]) -> dict[str, object]:
    try:
        identity, data = immutable_file_snapshot(path)
        parsed = parse_usb_button_transitions(data.decode(errors="replace"))
    except (OSError, JourneyError) as exc:
        return {"status": "INVALID", "reason": str(exc), "path": str(path)}
    if identity != expected_identity or parsed != expected_tuple:
        return {"status": "INVALID", "reason": "owned USB baseline changed",
                "path": str(path), "observedIdentity": identity,
                "observedTuple": parsed}
    return {"status": "VERIFIED", "path": str(path),
            "identity": identity, "parsedTuple": parsed}


def validate_single_usb_button_transition(
        before: dict[str, int], after: dict[str, int]) -> dict[str, int]:
    """Fail closed unless one held click produced exactly one down and one up."""
    keys = ("in", "out", "coalesced", "overflow", "hostSelected", "hostMotion",
            "hostButtons", "hostLockFailures")
    if set(before) != set(keys) or set(after) != set(keys):
        raise JourneyError("USB transition summary has an unexpected shape")
    if (before["in"] != before["out"] or after["in"] != after["out"] or
            before["coalesced"] != 0 or after["coalesced"] != 0 or
            before["overflow"] != 0 or after["overflow"] != 0 or
            before["hostSelected"] != 1 or after["hostSelected"] != 1 or
            before["hostLockFailures"] != 0 or after["hostLockFailures"] != 0):
        raise JourneyError("USB transition summaries are unbalanced or lossy")
    delta = {key: after[key] - before[key] for key in keys}
    if (delta["in"], delta["out"], delta["coalesced"], delta["overflow"],
            delta["hostButtons"], delta["hostLockFailures"]) != (2, 2, 0, 0, 2, 0):
        raise JourneyError("held decision did not produce exactly one USB down/up action")
    return delta


def held_decision_failure_reason(action: str, *, modal_zero: bool,
                                 crop_hashes: dict[str, str],
                                 disagree_welcome_exact: bool) -> str | None:
    """Classify the two measured post-release outcomes without selecting a result."""
    if not modal_zero:
        return f"held {action} lacks modal=0 parent corroboration"
    license_crops = {
        "header": "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
        "page": "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11"}
    license_exact = {key: crop_hashes.get(key) for key in license_crops} == license_crops
    if action == "Disagree" and not disagree_welcome_exact:
        return "held Disagree did not return exact authenticated Welcome state"
    if action == "Agree" and license_exact:
        return "held Agree did not leave the banked License page"
    return None


def retained_sample_truth(samples: list[dict[str, object]]) -> dict[str, object]:
    return {"samples": samples, "sampleCount": len(samples),
            "firstAndLastRetained": len(samples) == 2}


def held_frame_crops(path: Path) -> dict[str, str]:
    with Image.open(path) as handle:
        frame = handle.convert("RGB")
    return {
        "header": hashlib.sha256(frame.crop(
            (70, 109, 558, 156)).tobytes()).hexdigest(),
        "page": hashlib.sha256(frame.crop(
            (70, 156, 557, 363)).tobytes()).hexdigest(),
        "welcomeContent": hashlib.sha256(frame.crop(
            (70, 156, 557, 290)).tobytes()).hexdigest(),
    }


def has_installer_menu(snapshot) -> bool:
    items = ([item.text for menu in snapshot.menu_bar.menus for item in menu.items]
             if snapshot.menu_bar is not None else [])
    return ("About Mac OS Install..." in items and "Hide Mac OS Install" in items and
            "Mac OS Install" in items)


def bind_held_frame(raw_path: Path, png_path: Path,
                    expected_crops: dict[str, str]) -> dict[str, object]:
    actual_crops = held_frame_crops(png_path)
    if actual_crops != expected_crops:
        raise JourneyError("retained held-decision PNG no longer matches sampled crops")
    return {"rawUidump": str(raw_path), "rawSha256": sha256(raw_path),
            "png": str(png_path), "pngSha256": sha256(png_path),
            "cropHashes": actual_crops}


def exact_921_welcome(snapshot, *, installer_title: str,
                      expected_parent_ptr: str, actual_parent_ptr: str,
                      crop_hashes: dict[str, str], installer_menu: bool) -> bool:
    front = snapshot.front_window()
    if front is None:
        return False
    controls = [(item.index, item.text, item.enabled, item.actionable,
                 item.live_state, item.hidden,
                 (item.rect.left, item.rect.top, item.rect.right, item.rect.bottom))
                for item in front.items if item.type == "button"]
    return bool(
        not snapshot.modal_active and installer_menu and
        actual_parent_ptr == expected_parent_ptr and
        front.title == installer_title and front.active and front.visible and
        not front.is_dialog and
        (front.content_bounds.left, front.content_bounds.top,
         front.content_bounds.right, front.content_bounds.bottom) ==
            (66, 108, 572, 406) and
        (front.struct_bounds.left, front.struct_bounds.top,
         front.struct_bounds.right, front.struct_bounds.bottom) ==
            (60, 86, 579, 413) and
        controls == [
            (2, "Go Back", False, False, "live", False, (368, 374, 458, 394)),
            (3, "Continue", True, True, "live", False, (470, 374, 560, 394))] and
        crop_hashes.get("header") ==
            "b5b8a17842019548e7ae2c32f2a23364503350a051fb3b406f828e09f204bc17" and
        crop_hashes.get("welcomeContent") ==
            "35e361c1f0d2ab4423ce9968e3b2269c35a4e8f87e3ecd4d72af42352a52190b")


def validate_held_disagree_control(path: Path, caller_sha256: str,
                                    guest: GuestRelease) -> dict[str, object]:
    """Authenticate the formal negative control and snapshot its evidence.

    Agree is meaningful only after the same held-input mechanism has organically
    dismissed Disagree.  Return immutable bytes so the next run can take custody
    before launching; callers must never depend on the producer's prunable tree.
    """
    identity, receipt_bytes = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256:
        raise JourneyError("held-Disagree control differs from caller SHA-256")
    try:
        receipt = json.loads(receipt_bytes)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid held-Disagree control receipt: {exc}") from exc
    post = receipt.get("postDecision") or {}
    usb = receipt.get("usbButtonTransitions") or {}
    baseline = usb.get("baselineProvenance") or {}
    before, after, delta = usb.get("before"), usb.get("after"), usb.get("delta")
    exact_after = {**EXACT_ZERO_ACTION_USB, "in": 10, "out": 10,
                   "hostMotion": EXACT_ZERO_ACTION_USB["hostMotion"] + 4,
                   "hostButtons": 10}
    exact_delta = {key: after[key] - before[key] for key in EXACT_ZERO_ACTION_USB} \
        if isinstance(before, dict) and isinstance(after, dict) and \
        all(key in before and key in after for key in EXACT_ZERO_ACTION_USB) else None
    apm = receipt.get("targetClone", {}).get("stoppedLayout", {}).get("apm", [])
    layout_exact = (isinstance(apm, list) and
                    sum("Apple_Driver_ATA" in row for row in apm) == 2 and
                    sum("Apple_HFS" in row for row in apm) == 1)
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-held-disagree-diagnostic" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == guest.iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            post.get("verdict") == "VERIFIED_CONTROL" and
            post.get("dialogPtrDisappeared") is True and
            receipt.get("actions") == {"agree": 0, "disagree": 1,
                                        "startOrInstall": 0, "retries": 0} and
            usb.get("baselineValidation", {}).get("status") == "VERIFIED" and
            baseline.get("parsedTuple") == EXACT_ZERO_ACTION_USB and
            baseline.get("zeroActionLedger") == {"agree": 0, "disagree": 0,
                                                  "startOrInstall": 0, "retries": 0} and
            before == EXACT_ZERO_ACTION_USB and after == exact_after and
            delta == exact_delta and
            receipt.get("preparedTarget", {}).get("sourceUnchanged") is True and
            receipt.get("targetClone", {}).get("semanticLayoutPreserved") is True and
            layout_exact and
            receipt.get("shutdown") == {"authenticPowerdown": True,
                                         "processStopped": True, "dumpDone": True}):
        raise JourneyError("held-Disagree control contract differs")
    event = post.get("modalZeroAppEvent") or {}
    parent = receipt.get("welcomeControlAdmission", {}).get("parentPtr")
    try:
        same_parent = int(event.get("window"), 16) == int(parent, 16)
    except (TypeError, ValueError):
        same_parent = False
    if not (event.get("frontApp") == "Mac OS Install" and event.get("modal") == 0 and
            same_parent and isinstance(event.get("ageTicks"), int) and
            0 <= event["ageTicks"] <= 120):
        raise JourneyError("held-Disagree control lacks exact modal=0 parent event")
    frames = post.get("boundFrames")
    if not isinstance(frames, list) or len(frames) != 2:
        raise JourneyError("held-Disagree control requires two bound Welcome frames")
    snapshots = [{"name": "receipt", "identity": identity, "bytes": receipt_bytes}]
    seen_raw, seen_png, nonces, ticks = set(), set(), set(), []
    for ordinal, frame in enumerate(frames, 1):
        raw_identity, raw_bytes = immutable_file_snapshot(Path(frame["rawUidump"]))
        png_identity, png_bytes = immutable_file_snapshot(Path(frame["png"]))
        if (raw_identity["sha256"] != frame.get("rawSha256") or
                png_identity["sha256"] != frame.get("pngSha256")):
            raise JourneyError("held-Disagree bound frame hash differs")
        try:
            snapshot = uidump.Snapshot(json.loads(raw_bytes))
        except (json.JSONDecodeError, KeyError, TypeError) as exc:
            raise JourneyError(f"invalid held-Disagree bound UIDUMP: {exc}") from exc
        crops = held_frame_crops(Path(frame["png"]))
        actual_parent = vm_gate.window_ptr(snapshot, snapshot.front_window())
        if (frame.get("ordinal") != ordinal or frame.get("nonce") != snapshot.nonce or
                frame.get("ticks") != snapshot.raw.get("ticks") or
                frame.get("cropHashes") != crops or not exact_921_welcome(
                    snapshot, installer_title=guest.installer_window,
                    expected_parent_ptr=parent, actual_parent_ptr=actual_parent,
                    crop_hashes=crops, installer_menu=has_installer_menu(snapshot))):
            raise JourneyError("held-Disagree bound frame is not exact Welcome")
        seen_raw.add(raw_identity["path"]); seen_png.add(png_identity["path"])
        nonces.add(snapshot.nonce); ticks.append(snapshot.raw.get("ticks"))
        snapshots.extend(({"name": f"frame-{ordinal}.json", "identity": raw_identity,
                           "bytes": raw_bytes},
                          {"name": f"frame-{ordinal}.png", "identity": png_identity,
                           "bytes": png_bytes}))
    if len(seen_raw) != 2 or len(seen_png) != 2 or len(nonces) != 2 or not ticks[1] > ticks[0]:
        raise JourneyError("held-Disagree bound frames are not fresh and distinct")
    baseline_identity, baseline_bytes = immutable_file_snapshot(Path(baseline["ownedPath"]))
    if (baseline_identity != baseline.get("ownedIdentity") or
            parse_usb_button_transitions(baseline_bytes.decode(errors="replace")) !=
            EXACT_ZERO_ACTION_USB):
        raise JourneyError("held-Disagree baseline provenance differs")
    snapshots.append({"name": "baseline.log", "identity": baseline_identity,
                      "bytes": baseline_bytes})
    return {"receipt": receipt, "callerSha256": caller_sha256,
            "sourcePath": str(path.resolve()), "snapshots": snapshots}


def own_control_bundle(bundle: dict[str, object], artifacts: Path) -> dict[str, object]:
    owned = []
    for entry in bundle["snapshots"]:
        destination = artifacts / f"held-disagree-admission-{entry['name']}"
        with destination.open("xb") as handle:
            handle.write(entry["bytes"]); handle.flush(); os.fsync(handle.fileno())
        owned.append({"name": entry["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": entry["identity"]})
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "sourcePath": bundle["sourcePath"], "ownedArtifacts": owned}


def recheck_owned_control_bundle(provenance: dict[str, object]) -> bool:
    try:
        return all(immutable_file_identity(Path(row["path"])) == row["identity"]
                   for row in provenance["ownedArtifacts"])
    except (OSError, KeyError, TypeError, JourneyError):
        return False


PRESTART_SOURCE_SHA256 = \
    "3c959c53532f7e2991da39885a05a2e661d98997edfdfe996c31bc670a7c90bf"
PRESTART_CALIBRATION_SHA256 = \
    "9b7bf47d70f7f18921357fec5180b1e5a612ebecf57bf66a85c287a608ac6433"
PRESTART_CROPS = {
    "header": "0ec4dee3155d9795077542b5ec559de790726a3d095d9927aed2116486d8803e",
    "page": "0f82c1c31b6a7dfac0e786b8c534c8fa2c93df49f62701bdb5e217fc5422ac75",
    "welcomeContent": "2f15267e8a9503ae47949e801094fa800cbeeecc4b2761adc962119436188410",
}
PRESTART_DISAGREE_HASHES = {
    "receipt": "514155d27372307055b5ee98a039418aba033612033a077606399f0158582297",
    "frame-1.json": "420a7e5ebdd0dd9f631a4e3bb7c94e87cd3a941573045c8295a7220290df1ae8",
    "frame-1.png": "4b45b13ae4582477767d812c98ae55a2469354ec318455aa1b3a172599e53c4e",
    "frame-2.json": "cef90271fc916ffd67e3604bf14c9815d24961f1b2988628561ad643dc3f42ed",
    "frame-2.png": "4b45b13ae4582477767d812c98ae55a2469354ec318455aa1b3a172599e53c4e",
    "baseline.log": "7962f30c8ac2f66a34a4486f7ef88338043334121b08e5d1f5ca8b479edfcb68",
}
PRESTART_RUN_ARTIFACTS = {
    "stopped-layout.txt": ("installed-target-layout.txt",
        "8cb9c39bc434dba0968623905251de8962d7c63f4897526c96134f82bccfc4eb"),
    "host-exclusive.json": ("host-exclusive.json",
        "2cf169d36d0d946744ea1a39f085692b77dd3e6933af10cf5606998d7b2dd92b"),
    "boot.log": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/boot.log",
        "f095d3a9273e23d06e573fb292c54edfae2af2acf8a602cbc17f6cda7e88b119"),
    "launch": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/launch",
        "fb7bf9e9d744dd12d6a90fbc597b65a15e2707a0962cc807819f82b5383e5d6a"),
    "prefs": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/prefs",
        "f206e9b567c7da4c2e6882eec4c06b0739009a6489c3eabdffc64faae8d9b06f"),
    "verdict": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/verdict",
        "055b208941301a6a70b8e3540e24a7be0cba55d553911373a76a80421eeb5ce6"),
}


def _prestart_candidate_snapshots(source: Path, receipt: dict[str, object],
                                  *, require_banked_source: bool) -> list[dict[str, object]]:
    """Validate the candidate and snapshot every small file on which it relies."""
    post = receipt.get("postDecision") or {}
    usb = receipt.get("usbButtonTransitions") or {}
    admission = receipt.get("heldDisagreeControlAdmission") or {}
    exact_after = {**EXACT_ZERO_ACTION_USB, "in": 10, "out": 10,
                   "hostMotion": 16, "hostButtons": 10}
    exact_delta = {key: exact_after[key] - EXACT_ZERO_ACTION_USB[key]
                   for key in EXACT_ZERO_ACTION_USB}
    inventory = [(row.get("index"), row.get("type"), row.get("text"),
                  row.get("enabled"), row.get("actionable"), row.get("liveState"),
                  row.get("hidden"), row.get("rect"))
                 for row in post.get("inventory", [])]
    exact_inventory = [
        (1, "control", "", True, False, "live", False, [544, 1221, 560, 1349]),
        (2, "control", "", True, True, "live", False, [539, 121, 560, 141]),
        (3, "button", "Customize", True, True, "live", False, [78, 374, 178, 394]),
        (4, "button", "Options…", True, True, "live", False, [190, 374, 280, 394]),
        (5, "button", "Go Back", True, True, "live", False, [368, 374, 458, 394]),
        (6, "button", "Start", True, True, "live", False, [470, 374, 560, 394]),
    ]
    apm = receipt.get("targetClone", {}).get("stoppedLayout", {}).get("apm", [])
    event = post.get("modalZeroAppEvent") or {}
    parent = receipt.get("welcomeControlAdmission", {}).get("parentPtr")
    try:
        same_parent = int(event.get("window"), 16) == int(parent, 16)
    except (TypeError, ValueError):
        same_parent = False
    baseline = usb.get("baselineProvenance") or {}
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-held-agree-diagnostic" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == GUEST_RELEASES["921"].iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            post.get("verdict") == "CANDIDATE" and
            post.get("dialogPtrDisappeared") is True and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            usb.get("before") == EXACT_ZERO_ACTION_USB and
            usb.get("after") == exact_after and usb.get("delta") == exact_delta and
            usb.get("baselineValidation", {}).get("status") == "VERIFIED" and
            baseline.get("parsedTuple") == EXACT_ZERO_ACTION_USB and
            baseline.get("zeroActionLedger") == {"agree": 0, "disagree": 0,
                                                   "startOrInstall": 0, "retries": 0} and
            admission.get("verdict") == "VERIFIED_CONTROL" and
            admission.get("callerSha256") == PRESTART_DISAGREE_HASHES["receipt"] and
            admission.get("postCleanupValidation") == "VERIFIED" and
            receipt.get("preparedTarget", {}).get("sourceUnchanged") is True and
            receipt.get("preparedTarget", {}).get("sourceIdentity", {}).get("sha256") ==
                "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7" and
            receipt.get("preparedTarget", {}).get("sourceIdentity", {}).get("size") == 2147483648 and
            receipt.get("targetClone", {}).get("afterIdentity", {}).get("sha256") ==
                "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c" and
            receipt.get("targetClone", {}).get("afterIdentity", {}).get("size") == 2147483648 and
            receipt.get("targetClone", {}).get("semanticLayoutPreserved") is True and
            len(apm) == 9 and sum("Apple_Driver_ATA" in row for row in apm) == 2 and
            any("6 Apple_HFS" in row and "1216  4193071" in row and
                "vol='untitled' blessed=2" in row for row in apm) and
            receipt.get("shutdown") == {"processStopped": True,
                                         "authenticPowerdown": True, "dumpDone": True} and
            receipt.get("installerAtapi") == {"packet": 2255, "read10": 0,
                                               "read12": 2202, "blocks_read": 12712,
                                               "present": 1, "berr": 0} and
            inventory == exact_inventory and same_parent and
            event.get("frontApp") == "Mac OS Install" and event.get("modal") == 0 and
            event.get("title") == "Install Mac OS 9.2.1" and
            isinstance(event.get("ageTicks"), int) and 0 <= event["ageTicks"] <= 120):
        raise JourneyError("held-Agree receipt does not satisfy preStart calibration")

    frames = post.get("boundFrames")
    if not isinstance(frames, list) or len(frames) != 2:
        raise JourneyError("preStart calibration requires two bound frames")
    expected_frame_hashes = [
        ("7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
         "eb5debfc", 1586),
        ("1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
         "b658da2c", 1607),
    ]
    snapshots = []
    root_identity, root_bytes = immutable_file_snapshot(source)
    if require_banked_source and root_identity["sha256"] != PRESTART_SOURCE_SHA256:
        raise JourneyError("held-Agree receipt is not the banked 8Orlqd candidate")
    snapshots.append({"name": "candidate-receipt.json", "source": source,
                      "identity": root_identity, "bytes": root_bytes})
    for ordinal, (frame, expected) in enumerate(zip(frames, expected_frame_hashes,
                                                    strict=True), 1):
        raw_path, png_path = Path(frame["rawUidump"]), Path(frame["png"])
        raw_identity, raw_bytes = immutable_file_snapshot(raw_path)
        png_identity, png_bytes = immutable_file_snapshot(png_path)
        try:
            snap = uidump.Snapshot(json.loads(raw_bytes))
        except (json.JSONDecodeError, KeyError, TypeError) as exc:
            raise JourneyError(f"invalid preStart UIDUMP: {exc}") from exc
        front = snap.front_window()
        actual_inventory = [(item.index, item.type, item.text, item.enabled,
                             item.actionable, item.live_state, item.hidden,
                             [item.rect.left, item.rect.top,
                              item.rect.right, item.rect.bottom]) for item in front.items] \
            if front is not None else []
        if (frame.get("ordinal") != ordinal or raw_identity["sha256"] != expected[0] or
                frame.get("rawSha256") != expected[0] or
                png_identity["sha256"] !=
                    "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb" or
                frame.get("pngSha256") != png_identity["sha256"] or
                frame.get("nonce") != expected[1] or snap.nonce != expected[1] or
                frame.get("ticks") != expected[2] or snap.raw.get("ticks") != expected[2] or
                frame.get("cropHashes") != PRESTART_CROPS or
                held_frame_crops(png_path) != PRESTART_CROPS or
                snap.modal_active or front is None or front.title != "Install Mac OS 9.2.1" or
                not front.active or not front.visible or front.is_dialog or
                (front.content_bounds.left, front.content_bounds.top,
                 front.content_bounds.right, front.content_bounds.bottom) !=
                    (66, 108, 572, 406) or
                (front.struct_bounds.left, front.struct_bounds.top,
                 front.struct_bounds.right, front.struct_bounds.bottom) !=
                    (60, 86, 579, 413) or
                not has_installer_menu(snap) or actual_inventory != exact_inventory):
            raise JourneyError("preStart bound frame differs from exact calibration")
        snapshots.extend((
            {"name": f"candidate-frame-{ordinal}.json", "source": raw_path,
             "identity": raw_identity, "bytes": raw_bytes},
            {"name": f"candidate-frame-{ordinal}.png", "source": png_path,
             "identity": png_identity, "bytes": png_bytes}))
    if not frames[1]["ticks"] > frames[0]["ticks"] or \
            frames[0]["nonce"] == frames[1]["nonce"]:
        raise JourneyError("preStart bound frames are not fresh and distinct")
    if {PRESTART_CROPS["header"], PRESTART_CROPS["page"]} & {
            "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
            "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11",
            "f20ac6806fa155dcb1e5cb1eb7786ced275e4749f469b3c913023f4785e580a0",
            "7ddcbdd6252d7ae3b489a75a229f05ea31743636f9b4a06e0b79f7201f16196c"}:
        raise JourneyError("preStart crops do not differ from prior license states")

    baseline_path = Path(baseline["ownedPath"])
    baseline_identity, baseline_bytes = immutable_file_snapshot(baseline_path)
    if (baseline_identity != baseline.get("ownedIdentity") or
            baseline_identity["sha256"] != PRESTART_DISAGREE_HASHES["baseline.log"] or
            parse_usb_button_transitions(baseline_bytes.decode(errors="replace")) !=
            EXACT_ZERO_ACTION_USB):
        raise JourneyError("preStart Agree USB baseline differs")
    snapshots.append({"name": "candidate-baseline.log", "source": baseline_path,
                      "identity": baseline_identity, "bytes": baseline_bytes})

    owned_disagree = admission.get("ownedArtifacts")
    if not isinstance(owned_disagree, list) or \
            [row.get("name") for row in owned_disagree] != list(PRESTART_DISAGREE_HASHES):
        raise JourneyError("preStart formal Disagree bundle is incomplete")
    for row in owned_disagree:
        path = Path(row["path"])
        identity, payload = immutable_file_snapshot(path)
        if identity != row.get("identity") or \
                identity["sha256"] != PRESTART_DISAGREE_HASHES[row["name"]]:
            raise JourneyError("preStart formal Disagree artifact differs")
        snapshots.append({"name": f"disagree-{row['name']}", "source": path,
                          "identity": identity, "bytes": payload})
    run_root = Path(frames[0]["rawUidump"]).parent
    for name, (path_text, digest) in PRESTART_RUN_ARTIFACTS.items():
        path = run_root / path_text if not path_text.startswith("/") else Path(path_text)
        identity, payload = immutable_file_snapshot(path)
        if identity["sha256"] != digest:
            raise JourneyError(f"preStart run artifact differs: {name}")
        snapshots.append({"name": f"run-{name}", "source": path,
                          "identity": identity, "bytes": payload})
    return snapshots


def _write_owned_snapshot(destination: Path, row: dict[str, object]) -> dict[str, object]:
    out = destination / row["name"]
    with out.open("xb") as handle:
        handle.write(row["bytes"])
        handle.flush()
        os.fsync(handle.fileno())
    return {"name": row["name"], "path": str(out.resolve()),
            "identity": immutable_file_identity(out), "sourceIdentity": row["identity"]}


def produce_prestart_calibration(source: Path, caller_sha256: str,
                                 destination: Path) -> dict[str, object]:
    """Own and calibrate the exact candidate without authorizing Start.

    The producer receipt remains CANDIDATE.  This derived receipt verifies only
    the immutable pre-Start pixels/control geometry, preventing calibration from
    being mistaken for an install or acceptance result.
    """
    identity, data = immutable_file_snapshot(source)
    if identity["sha256"] != caller_sha256:
        raise JourneyError("held-Agree receipt differs from caller SHA-256")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid held-Agree receipt: {exc}") from exc
    snapshots = _prestart_candidate_snapshots(source, receipt, require_banked_source=True)
    media_specs = (
        (Path("/Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso"),
         GUEST_RELEASES["921"].iso_sha256),
        (Path(receipt["preparedTarget"]["sourceIdentity"]["path"]),
         "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7"),
        (Path(receipt["targetClone"]["afterIdentity"]["path"]),
         "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c"),
    )
    media_identities = []
    for path, expected in media_specs:
        media_identity = immutable_file_identity(path)
        if media_identity["sha256"] != expected:
            raise JourneyError("preStart media bytes differ from stopped receipt")
        media_identities.append(media_identity)
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    # Revalidate every producer only after all copies are durable.  This closes
    # the race where a coherent-looking bundle could combine two source states.
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("preStart source dependency changed during ownership transfer")
    if any(
            immutable_file_identity(path) != before
            for (path, _expected), before in zip(media_specs, media_identities, strict=True)):
        raise JourneyError("preStart media changed during calibration")
    calibration = {
        "verdict": "INCONCLUSIVE", "sourceVerdict": "CANDIDATE",
        "preStartCalibration": {"verdict": "VERIFIED_PRESTART_CALIBRATION",
            "startControl": {"index": 6, "rect": [470, 374, 560, 394],
                             "center": [515, 384], "actions": 0},
            "targetStatement": "Click Start to install Mac OS 9.2.1 on “untitled.”",
            "cropHashes": PRESTART_CROPS},
        "sourceReceiptSha256": caller_sha256,
        "media": {"isoSha256": GUEST_RELEASES["921"].iso_sha256,
                  "preparedTargetSha256":
                      "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7",
                  "stoppedTargetSha256":
                      "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c",
                  "semanticLayoutPreserved": True,
                  "mediaBytesOwned": False,
                  "identityEvidenceOwned": True,
                  "productionBytesRevalidated": True,
                  "identities": media_identities},
        "sourceArtifactsSelfContained": True,
        "actions": {"agree": 1, "disagree": 0, "startOrInstall": 0, "retries": 0},
        "ownedArtifacts": owned,
        "noForge": "calibration owns observations; it performs no guest input or result write",
    }
    out = destination / "prestart-calibration.json"
    with out.open("x", encoding="utf-8") as handle:
        json.dump(calibration, handle, indent=2)
        handle.write("\n")
        handle.flush()
        os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result = dict(calibration)
    result["receiptPath"] = str(out.resolve())
    result["receiptSha256"] = sha256(out)
    if not recheck_prestart_calibration(out, result["receiptSha256"]):
        raise JourneyError("owned preStart calibration failed immediate recheck")
    return result


def recheck_prestart_calibration(path: Path, caller_sha256: str) -> bool:
    """Fail closed if the derived receipt or any owned byte has changed."""
    try:
        identity, data = immutable_file_snapshot(path)
        if identity["sha256"] != caller_sha256:
            return False
        receipt = json.loads(data)
        if not (receipt.get("verdict") == "INCONCLUSIVE" and
                receipt.get("sourceVerdict") == "CANDIDATE" and
                receipt.get("sourceReceiptSha256") == PRESTART_SOURCE_SHA256 and
                receipt.get("preStartCalibration", {}).get("verdict") ==
                    "VERIFIED_PRESTART_CALIBRATION" and
                receipt.get("preStartCalibration", {}).get("startControl", {}).get(
                    "actions") == 0 and
                receipt.get("actions", {}).get("startOrInstall") == 0 and
                receipt.get("sourceArtifactsSelfContained") is True and
                receipt.get("media", {}).get("mediaBytesOwned") is False and
                receipt.get("media", {}).get("identityEvidenceOwned") is True and
                receipt.get("media", {}).get("productionBytesRevalidated") is True and
                len(receipt.get("media", {}).get("identities", [])) == 3 and
                len(receipt.get("ownedArtifacts", [])) == 18):
            return False
        for row in receipt["ownedArtifacts"]:
            if immutable_file_identity(Path(row["path"])) != row["identity"]:
                return False
        expected = {
            "candidate-receipt.json": PRESTART_SOURCE_SHA256,
            "candidate-frame-1.json":
                "7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
            "candidate-frame-1.png":
                "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
            "candidate-frame-2.json":
                "1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
            "candidate-frame-2.png":
                "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
            "candidate-baseline.log": PRESTART_DISAGREE_HASHES["baseline.log"],
            **{f"disagree-{name}": digest
               for name, digest in PRESTART_DISAGREE_HASHES.items()},
            **{f"run-{name}": digest
               for name, (_path, digest) in PRESTART_RUN_ARTIFACTS.items()},
        }
        if ({row["name"]: row["identity"]["sha256"]
             for row in receipt["ownedArtifacts"]} != expected):
            return False
        return True
    except (OSError, StopIteration, KeyError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_prestart_calibration_bundle(path: Path,
                                         caller_sha256: str) -> dict[str, object]:
    """Snapshot the exact calibration and every dependency it owns.

    The validator owns the receipt schema rather than trusting a caller's label;
    neither its root bytes nor an owned dependency may differ.  The returned
    bytes let a live run take custody before launch.
    """
    identity, data = immutable_file_snapshot(path)
    if caller_sha256 != PRESTART_CALIBRATION_SHA256 or \
            identity["sha256"] != caller_sha256:
        raise JourneyError("preStart calibration differs from caller SHA-256")
    if not recheck_prestart_calibration(path, caller_sha256):
        raise JourneyError("preStart calibration bundle is INVALID")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid preStart calibration receipt: {exc}") from exc
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("sourceVerdict") == "CANDIDATE" and
            receipt.get("preStartCalibration", {}).get("verdict") ==
                "VERIFIED_PRESTART_CALIBRATION" and
            receipt.get("preStartCalibration", {}).get("startControl") == {
                "index": 6, "rect": [470, 374, 560, 394],
                "center": [515, 384], "actions": 0} and
            receipt.get("preStartCalibration", {}).get("cropHashes") == PRESTART_CROPS and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            receipt.get("sourceArtifactsSelfContained") is True and
            receipt.get("media", {}).get("productionBytesRevalidated") is True):
        raise JourneyError("preStart calibration semantic contract differs")
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("preStart calibration owned dependency differs")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "sourcePath": str(path.resolve()),
            "receipt": receipt, "snapshots": snapshots}


def own_prestart_calibration_bundle(bundle: dict[str, object],
                                    artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"prestart-calibration-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"])
            handle.flush()
            os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "sourcePath": bundle["sourcePath"], "ownedArtifacts": owned}


def recheck_owned_prestart_calibration(provenance: dict[str, object]) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and
                    provenance.get("callerSha256") == PRESTART_CALIBRATION_SHA256 and
                    len(rows) == 19 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


ATA_SLAVE_BASELINE = {"slave_sel": 10, "absent_slave_cmd": 0, "slave_cmd": 67,
                      "identify": 5, "init_params": 2, "read": 48, "write": 4,
                      "sec_rd": 114, "sec_wr": 11, "berr": 0}
ATAPI_COPY_BASELINE = {"packet": 2255, "read10": 0, "read12": 2202,
                       "blocks_read": 12712, "present": 1, "berr": 0}
ONE_START_ATA_CONTROL = {"slave_sel": 9, "absent_slave_cmd": 0, "slave_cmd": 66,
                         "identify": 5, "init_params": 2, "read": 48, "write": 5,
                         "sec_rd": 114, "sec_wr": 20, "berr": 0}
ONE_START_ATAPI_CONTROL = {"packet": 2250, "read10": 0, "read12": 2197,
                           "blocks_read": 12706, "present": 1, "berr": 0}


def parse_ata_slave_summary(text: str) -> dict[str, int]:
    """Parse the anchored slave segment; master fields intentionally duplicate names."""
    lines = [line for line in text.splitlines() if line.startswith("[ATA] reads=")]
    if len(lines) != 1:
        raise JourneyError("expected exactly one final ATA summary")
    match = re.search(
        r"(?:^| )slave_sel=(\d+) absent_slave_cmd=(\d+) slave_cmd=(\d+) "
        r"identify=(\d+) init_params=(\d+) read=(\d+) write=(\d+) "
        r"sec_rd=(\d+) sec_wr=(\d+)(?: |$)", lines[0])
    berr = re.search(r"(?:^| )berr=(\d+) order=", lines[0])
    if match is None or berr is None:
        raise JourneyError("ATA summary lacks anchored slave geometry")
    names = ("slave_sel", "absent_slave_cmd", "slave_cmd", "identify",
             "init_params", "read", "write", "sec_rd", "sec_wr")
    return {**dict(zip(names, map(int, match.groups()), strict=True)),
            "berr": int(berr.group(1))}


def copy_io_delta(text: str, *,
                  ata_baseline: dict[str, int] = ATA_SLAVE_BASELINE,
                  atapi_baseline: dict[str, int] = ATAPI_COPY_BASELINE) -> dict[str, object]:
    ata = parse_ata_slave_summary(text)
    atapi_lines = [line for line in text.splitlines()
                   if line.startswith("[ATAPI-SHARED] reads=")]
    if len(atapi_lines) != 1:
        raise JourneyError("expected exactly one final ATAPI summary")
    atapi = {}
    for key in ("packet", "read10", "read12", "blocks_read", "present", "berr"):
        match = re.search(rf"(?:^| ){key}=(\d+)(?: |$)", atapi_lines[0])
        if match is None:
            raise JourneyError(f"ATAPI summary lacks {key}")
        atapi[key] = int(match.group(1))
    ata_delta = {key: ata[key] - ata_baseline[key] for key in ata_baseline}
    atapi_delta = {key: atapi[key] - atapi_baseline[key] for key in atapi_baseline}
    verified = bool(
        ata["absent_slave_cmd"] == 0 and ata["berr"] == 0 and
        atapi["present"] == 1 and atapi["berr"] == 0 and
        all(ata_delta[key] >= 0 for key in
            ("slave_sel", "slave_cmd", "identify", "init_params",
             "read", "write", "sec_rd", "sec_wr")) and
        all(atapi_delta[key] >= 0 for key in
            ("packet", "read10", "read12", "blocks_read")) and
        ata_delta["write"] > 0 and ata_delta["sec_wr"] > 0 and
        atapi_delta["blocks_read"] > 0 and
        atapi_delta["read10"] + atapi_delta["read12"] > 0 and
        atapi_delta["packet"] > 0)
    return {"verdict": "VERIFIED_COPY_IO" if verified else "INCONCLUSIVE",
            "baseline": {"ataSlave": ata_baseline, "atapi": atapi_baseline},
            "after": {"ataSlave": ata, "atapi": atapi},
            "delta": {"ataSlave": ata_delta, "atapi": atapi_delta}}


def exact_prestart_structure(snapshot) -> bool:
    front = snapshot.front_window()
    if front is None:
        return False
    inventory = [(item.index, item.type, item.text, item.enabled, item.actionable,
                  item.live_state, item.hidden,
                  [item.rect.left, item.rect.top, item.rect.right, item.rect.bottom])
                 for item in front.items]
    return bool(not snapshot.modal_active and front.title == "Install Mac OS 9.2.1" and
        front.active and front.visible and not front.is_dialog and
        (front.content_bounds.left, front.content_bounds.top,
         front.content_bounds.right, front.content_bounds.bottom) == (66, 108, 572, 406) and
        (front.struct_bounds.left, front.struct_bounds.top,
         front.struct_bounds.right, front.struct_bounds.bottom) == (60, 86, 579, 413) and
        has_installer_menu(snapshot) and
        inventory == [
            (1, "control", "", True, False, "live", False, [544, 1221, 560, 1349]),
            (2, "control", "", True, True, "live", False, [539, 121, 560, 141]),
            (3, "button", "Customize", True, True, "live", False, [78, 374, 178, 394]),
            (4, "button", "Options…", True, True, "live", False, [190, 374, 280, 394]),
            (5, "button", "Go Back", True, True, "live", False, [368, 374, 458, 394]),
            (6, "button", "Start", True, True, "live", False, [470, 374, 560, 394])])


def exact_prestart_snapshot(snapshot, png: Path) -> bool:
    """Keep the admitted two-frame pixel contract strict and cursor-positioned."""
    return exact_prestart_structure(snapshot) and held_frame_crops(png) == PRESTART_CROPS


PRESTART_CURSOR_COMPONENTS = (
    ("oldPageCursor", (454, 311, 465, 327), 97,
     "f5f04ea033e46637f32ee31c83c119552aeb02a96531fb2c9e05d9c1ff3984f1"),
    ("newStartCursor", (510, 378, 521, 394), 83,
     "89c4abae69fcfb96dca166acb66f6fa7d14c8abff21821a66474e32fb4fe74ac"),
)
PRESTART_CLOCK_BOX = (449, 5, 473, 14)
PRESTART_MASKED_FRAME_SHA256 = \
    "2f646df19a41c200a2b6ae0fb5b2010d7e7841d6d08643cf3c41ef8facb6eaef"


def prestart_masked_frame_sha256(frame: Image.Image) -> str:
    masked = frame.convert("RGB").copy()
    for _name, box, _count, _digest in PRESTART_CURSOR_COMPONENTS:
        masked.paste((0, 0, 0), box)
    masked.paste((0, 0, 0), PRESTART_CLOCK_BOX)
    return hashlib.sha256(masked.tobytes()).hexdigest()


def validate_prestart_cursor_relocation(reference: Path,
                                        prepress: Path) -> dict[str, object]:
    """Prove exact cursor relocation while excluding only the calibrated menu clock."""
    with Image.open(reference) as handle:
        before = handle.convert("RGB")
    with Image.open(prepress) as handle:
        after = handle.convert("RGB")
    if before.size != (640, 480) or after.size != (640, 480):
        raise JourneyError("preStart cursor-relocation frames are not exact 640x480")
    difference = ImageChops.difference(before, after)
    difference_sha256 = hashlib.sha256(difference.tobytes()).hexdigest()
    changed = [(x, y) for y in range(480) for x in range(640)
               if difference.getpixel((x, y)) != (0, 0, 0)]
    components = []
    admitted = set()
    for name, box, expected_count, expected_digest in PRESTART_CURSOR_COMPONENTS:
        left, top, right, bottom = box
        points = [(x, y) for x, y in changed
                  if left <= x < right and top <= y < bottom]
        if not points:
            actual_box = None
        else:
            actual_box = (min(x for x, _y in points), min(y for _x, y in points),
                          max(x for x, _y in points) + 1,
                          max(y for _x, y in points) + 1)
        component_digest = hashlib.sha256(difference.crop(box).tobytes()).hexdigest()
        if (len(points) != expected_count or actual_box != box or
                component_digest != expected_digest):
            raise JourneyError(f"preStart {name} cursor component differs")
        admitted.update(points)
        components.append({"name": name, "box": list(box),
                           "changedPixels": len(points),
                           "differenceSha256": component_digest})
    clock_left, clock_top, clock_right, clock_bottom = PRESTART_CLOCK_BOX
    clock_points = [(x, y) for x, y in changed if (x, y) not in admitted]
    if any(not (clock_left <= x < clock_right and clock_top <= y < clock_bottom)
           for x, y in clock_points):
        raise JourneyError("preStart pixels changed outside exact cursor components")
    clock_bbox = (None if not clock_points else
                  [min(x for x, _y in clock_points), min(y for _x, y in clock_points),
                   max(x for x, _y in clock_points) + 1,
                   max(y for _x, y in clock_points) + 1])
    masked_digests = [prestart_masked_frame_sha256(frame) for frame in (before, after)]
    if masked_digests != [PRESTART_MASKED_FRAME_SHA256] * 2:
        raise JourneyError("preStart semantic pixels differ outside calibrated masks")
    mask_area = sum((right - left) * (bottom - top)
                    for _name, (left, top, right, bottom), _count, _digest
                    in PRESTART_CURSOR_COMPONENTS)
    return {"verdict": "VERIFIED_CURSOR_RELOCATION",
            "reference": {"path": str(reference), "sha256": sha256(reference)},
            "prepress": {"path": str(prepress), "sha256": sha256(prepress)},
            "frameSize": [640, 480], "changedPixels": len(changed),
            "differenceSha256": difference_sha256,
            "components": components, "byteEqualityOutsideMasks": True,
            "clockExclusion": {"box": list(PRESTART_CLOCK_BOX),
                "areaPixels": ((clock_right - clock_left) * (clock_bottom - clock_top)),
                "changedPixels": len(clock_points), "changedBoundingBox": clock_bbox,
                "limitedToMenuClock": True},
            "maskedFrameSha256": PRESTART_MASKED_FRAME_SHA256,
            "maskedReferenceSha256": masked_digests[0],
            "maskedPrepressSha256": masked_digests[1],
            "maskAreaPixels": mask_area, "startControlAreaPixels": 90 * 20,
            "limitedExclusion": ("only pixels inside the independently calibrated menu-clock "
                                 "box are ignored; no installer pixels are ignored"),
            "boundedUnknown": ("pixels under the new cursor are unobservable in prepress; "
                               "Start semantics are independently bound by UIDUMP")}


def copy_progress_signature(snapshot) -> tuple[object, ...] | None:
    """Recognize only a visible nonmodal 9.2.1 copy/progress parent."""
    front = snapshot.front_window()
    if (snapshot.modal_active or front is None or front.is_dialog or
            front.title != "Install Mac OS 9.2.1" or not front.active or
            not front.visible or not has_installer_menu(snapshot)):
        return None
    visible = [item for item in front.items if not item.hidden and
               item.rect.top < 480 and item.rect.bottom > 0]
    texts = [item.text.strip() for item in visible if item.text.strip()]
    folded = "\n".join(texts).casefold()
    grammar = tuple(token for token in
                    ("installing", "copying", "items remaining", "time remaining",
                     "preparing", "processing") if token in folded)
    buttons = [(item.text, item.actionable, item.live_state)
               for item in visible if item.type == "button"]
    if (not grammar or any(item.text == "Start" for item in visible) or
            any(item.actionable is True and item.text not in ("Stop", "Cancel")
                for item in visible if item.type == "button") or
            buttons not in ([], [("Stop", True, "live")], [("Cancel", True, "live")])):
        return None
    return (front.title, tuple(texts), tuple(buttons), grammar,
            tuple((item.type, item.text, item.enabled, item.actionable,
                   item.live_state, item.hidden,
                   item.rect.left, item.rect.top, item.rect.right, item.rect.bottom)
                  for item in front.items))


ONE_START_RECEIPT_SHA256 = \
    "fa951c7f8edeba6db5a1bc9fc0230b38dea49f00f622938b1bbcd0f81868f69f"
ONE_START_CONTROL_BUNDLE_SHA256 = \
    "52c0aeeb4ba4a74acb9327e2e9bac6a495c1c15d750ada219e7ffe9f223c48c7"
ONE_START_BANKED_EVIDENCE = {
    "prepress-ui": "edf03d206bb1e0f80cf5753285285eab2ed38632cfdf7b13382d2e91671558b7",
    "prepress-png": "cb2866de991c9daf77efcefa54b79e7eb6b0dbc4420b9b9ff3bf0597b1553200",
    "held-start-png": "563de7475b78e6770ac4569a8b907251c96636c111ea70ee1d3f3236dcb8d3eb",
    "observed-1-rawUidump": "bc839a0767f6383f2d4b622f0b928dde04c309b966d16bade47ce31ca0fd26eb",
    "observed-1-text": "e3c0aa27e7c5788a5cf8705fc0188569c8ae59cbf4f5e912fab3f65dae6aa827",
    "observed-1-png": "70b8b9554c6352604abd4654b9ef8fb25447734f2a316ea1858c6b5ca881c8c7",
    "run-boot.log": "0088ab1218735a324968eafcfca69d326cf9c70c928e5e41cb2bdffca721a3ec",
    "run-host-exclusive.json":
        "a5cf694531858dc92cf42c7451e3426264c362062719722e17523d4ec94e510d",
}
ONE_START_CONTROL_OWNED = {
    "receipt.json": ONE_START_RECEIPT_SHA256,
    "calibration-receipt.json": PRESTART_CALIBRATION_SHA256,
    "calibration-dependency-candidate-receipt.json": PRESTART_SOURCE_SHA256,
    "calibration-dependency-candidate-frame-1.json":
        "7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
    "calibration-dependency-candidate-frame-1.png":
        "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
    "calibration-dependency-candidate-frame-2.json":
        "1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
    "calibration-dependency-candidate-frame-2.png":
        "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
    "calibration-dependency-candidate-baseline.log":
        PRESTART_DISAGREE_HASHES["baseline.log"],
    **{f"calibration-dependency-disagree-{name}": digest
       for name, digest in PRESTART_DISAGREE_HASHES.items()},
    **{f"calibration-dependency-run-{name}": digest
       for name, (_path, digest) in PRESTART_RUN_ARTIFACTS.items()},
    **ONE_START_BANKED_EVIDENCE,
}


def post_start_state(snapshot, app_event: dict[str, object] | None) -> str:
    """Name the measured post-Start frontier without treating no front window as modal."""
    windows = getattr(snapshot, "windows", ())
    hidden = {window.title: window for window in windows
              if window.title in ("Install Mac OS 9.2.1", "Help")}
    installer_hidden = (set(hidden) == {"Install Mac OS 9.2.1", "Help"} and all(
        not window.visible and not window.active and
        [window.content_bounds.left, window.content_bounds.top,
         window.content_bounds.right, window.content_bounds.bottom] == [0, 0, 0, 0] and
        [window.struct_bounds.left, window.struct_bounds.top,
         window.struct_bounds.right, window.struct_bounds.bottom] == [0, 0, 0, 0] and
        all(item.actionable is not True for item in window.items)
        for window in hidden.values()))
    if (not snapshot.modal_active and snapshot.raw.get("frontWindowIndex") == -1 and
            app_event is not None and app_event.get("frontApp") == "Finder" and
            app_event.get("modal") == 0 and installer_hidden):
        return "FINDER_FRONT_WITH_INSTALLER_HIDDEN_AFTER_START"
    front = snapshot.front_window()
    if snapshot.modal_active:
        return "MODAL_AFTER_START"
    if front is None:
        return "NO_STRUCTURED_FRONT_WINDOW_AFTER_START"
    if front.is_dialog:
        return "DIALOG_AFTER_START"
    if (copy_progress_signature(snapshot) and app_event is not None and
            app_event.get("frontApp") == "Mac OS Install" and
            app_event.get("modal") == 0):
        return "INSTALLER_PROGRESS"
    return "AMBIGUOUS_AFTER_START"


def post_start_app_event(boot_log: Path, snapshot, *,
                         after_ticks: int = -1) -> dict[str, object] | None:
    """Select the bounded APP event for either Finder-hidden or installer-front state."""
    if snapshot.front_window() is not None:
        expected_modal = 1 if snapshot.front_window().is_dialog else 0
        event = recent_modal_app_event(boot_log, snapshot,
            expected_app="Mac OS Install", expected_modal=expected_modal,
            max_age_ticks=300)
        return event if event is not None and event["ticks"] > after_ticks else None
    ticks = snapshot.raw.get("ticks")
    if not isinstance(ticks, int) or isinstance(ticks, bool):
        return None
    pattern = re.compile(
        r"^\[APP\] frontApp='([^']*)' modal=(\d+) win=(0x[0-9a-fA-F]+) "
        r"title='([^']*)' ticks=(\d+)$")
    events = []
    for line in boot_log.read_text(errors="replace").splitlines():
        match = pattern.match(line)
        if match and after_ticks < int(match.group(5)) <= ticks:
            events.append({"frontApp": match.group(1), "modal": int(match.group(2)),
                           "window": match.group(3).lower(), "title": match.group(4),
                           "ticks": int(match.group(5)), "line": line})
    if not events:
        return None
    event = events[-1]
    age = ticks - event["ticks"]
    if not (event["frontApp"] == "Finder" and event["modal"] == 0 and
            event["title"] == "Mac OS 9.2.1" and age <= 300):
        return None
    return {**event, "snapshotTicks": ticks, "ageTicks": age, "maxAgeTicks": 300}


COPY_SHEET_STATIC_CROPS = {
    "installSoftware": ((65, 108, 573, 158),
        "860be002fc642942ed7762f5b916784212d578555791afc9ca9c49e9011c9386"),
    "targetStatement": ((65, 158, 573, 207),
        "2a78920c627776c15be3291c7d64c41f365bc476a744d304d15eaeb02615ec01"),
    "status": ((133, 220, 423, 240),
        "9f181bdf8e184621420168f56694575fe222cb804581100d4652d3761299aa39"),
    "eta": ((133, 266, 423, 282),
        "6ccef101cef28d16d4f51061a5d5897ef0c3b36784b0a837c37fd3d65411ffa4"),
}
COPY_SHEET_BAR_BOX = (133, 249, 423, 261)
COPY_SHEET_SOURCE_SHA256 = \
    "d3a7a4243002c8013e6841b4a226f349787daeb974e4a87109adfd5a300a5514"
COPY_SHEET_SOURCE_EVIDENCE = {
    "sheet-raw.json": "f7f96ebe8a8902134c5c3b668e02e007c633f89cff8c31ca35f44db23d1cdcd3",
    "sheet-text.txt": "288b0fb0c424637f1a6b47ed409d4aad040f494ebb69511c39fe757c81f4981f",
    "sheet.png": "1e0e305ba43bf7776d78652a9f22eebd2b56433eecabd5bb6d009d7f5f45bcf3",
    "boot.log": "60ccede3548feb773379bee951e3e032675e5d1a938404a0381febc9f5ad500c",
    "host-exclusive.json":
        "425ad73404d4714a1f0b913a627164fbfd25a4d8c97bb1d991e4175e0dad055a",
}
COPY_SHEET_SECOND_SOURCE = Path(
    "/private/tmp/ns1151-native921-start-observer.f8d52409f/artifacts/"
    "inspect-installer-one-start-observer.json")
COPY_SHEET_SECOND_SHA256 = \
    "890e0e5cd116cc316631a03381a52a83fe276ec22f418d34465b087424e3ea58"
COPY_SHEET_SECOND_EVIDENCE = {
    "sheet-raw.json": "46fbce2765ae94206f34a2891369dc963fb60783883e50920ee6ccc34b4ad09d",
    "sheet-text.txt": "288b0fb0c424637f1a6b47ed409d4aad040f494ebb69511c39fe757c81f4981f",
    "sheet.png": "c144c24068c6db025022fc555bbdabd17fcb78a91874b99ee877c18b41159d65",
    "boot.log": "217065c409997ddb79644173dd8585c7b69e2d0148ec70babf11040334c4a04d",
    "host-exclusive.json":
        "354c94fd73e43b0d4de96fad9b6e648e94403f15f7de6ba9f7c36352af9d4cf8",
}

STAGE_TRANSITION_SOURCE_SHA256 = \
    "7e54b3220d79443d395d6e6d09d20e5b16e45a3a4f22073d4c186105ae588a65"
STAGE_TRANSITION_BUNDLE_SHA256 = \
    "0446653c658b91f9f0a9361c08d5c2092786b776581edee8247508e9e360c8c0"
STAGE_TRANSITION_NAMES_SHA256 = \
    "490a012a1b05a883034fbcaf66b5b81a8f57f91748a24054336d5c337411dc50"
INSTALLING_STATUS_SHA256 = \
    "afacb974ec27e15c3e3630221fdf0edbee7ebd94fc2039629951449836dc5f8a"
INSTALLING_ETA_SHA256 = \
    "b10f18d8ee8c0b4901a445bc87fe0c6c963206db74a94ee7620b2c9c44f58180"


def installing_stage_landmark(snapshot, png: Path,
                              app_event: dict[str, object] | None) -> dict[str, object] | None:
    """Recognize the separately calibrated Installing epoch, never an A/B/A continuation."""
    base = copy_sheet_landmark_structure(snapshot, app_event)
    if base is None:
        return None
    progress = base["progress"]
    if progress.live.value <= 0:
        return None
    try:
        with Image.open(png) as handle:
            frame = handle.convert("RGB")
    except OSError:
        return None
    if frame.size != (640, 480):
        return None
    status = hashlib.sha256(frame.crop(COPY_SHEET_STATIC_CROPS["status"][0]).tobytes()).hexdigest()
    eta = hashlib.sha256(frame.crop(COPY_SHEET_STATIC_CROPS["eta"][0]).tobytes()).hexdigest()
    header = {name: hashlib.sha256(frame.crop(box).tobytes()).hexdigest()
              for name, (box, _digest) in COPY_SHEET_STATIC_CROPS.items()
              if name in ("installSoftware", "targetStatement")}
    if (status != INSTALLING_STATUS_SHA256 or eta != INSTALLING_ETA_SHA256 or
            any(header[name] != COPY_SHEET_STATIC_CROPS[name][1] for name in header)):
        return None
    return {"kind": "INSTALLING_MAC_OS_9_2_1", "stageOrdinal": 2,
            "statusSha256": status, "etaSha256": eta,
            "barSha256": hashlib.sha256(
                frame.crop(COPY_SHEET_BAR_BOX).tobytes()).hexdigest(),
            "controlRange": {"min": progress.live.min, "value": progress.live.value,
                             "max": progress.live.max},
            "dialogPtr": vm_gate.window_ptr(snapshot, snapshot.front_window()),
            "parentPtr": vm_gate.window_ptr(snapshot, snapshot.windows[1])}


def installer_worker_front_sheet_unobservable(snapshot) -> dict[str, object] | None:
    """Recognize the calibrated B epoch where Backend A cannot expose sheet items."""
    front = snapshot.front_window()
    if (front is None or front.title != "" or front.is_dialog or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [60, 86, 579, 413] or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [0, 0, 0, 0] or
            front.items or (snapshot.menu_bar is not None and snapshot.menu_bar.menus)):
        return None
    return {"kind": "INSTALLER_WORKER_FRONT_SHEET_UNOBSERVABLE",
            "ptr": vm_gate.window_ptr(snapshot, front), "active": front.active}


def copy_sheet_landmark_structure(snapshot, app_event: dict[str, object] | None) -> \
        dict[str, object] | None:
    """Return the common guest-owned progress structure without interpreting its pixels."""
    front = snapshot.front_window()
    if (front is None or not front.is_dialog or not front.active or not front.visible or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [124, 214, 514, 284] or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [118, 208, 521, 291] or
            app_event is None or app_event.get("frontApp") != "Mac OS Install" or
            app_event.get("modal") != 1 or len(snapshot.windows) != 3):
        return None
    parent, help_window = snapshot.windows[1], snapshot.windows[2]
    cancel = [item for item in front.items if item.type == "button"]
    controls = [item for item in front.items if item.type == "control"]
    starts = [item for item in parent.items if item.type == "button" and item.text == "Start"]
    actionable = [item.text for window in snapshot.windows for item in window.items
                  if item.actionable is True]
    if (parent.title != "Install Mac OS 9.2.1" or not parent.visible or parent.active or
            len(cancel) != 1 or cancel[0].text != "Cancel" or cancel[0].actionable is not True or
            actionable != ["Cancel"] or len(controls) != 1 or controls[0].live is None or
            controls[0].live.source != "ControlRecord" or not controls[0].live.visible or
            not isinstance(controls[0].live.min, int) or isinstance(controls[0].live.min, bool) or
            controls[0].live.min != 0 or not isinstance(controls[0].live.max, int) or
            isinstance(controls[0].live.max, bool) or not 0 < controls[0].live.max <= 32767 or
            not isinstance(controls[0].live.value, int) or isinstance(controls[0].live.value, bool) or
            not controls[0].live.min <= controls[0].live.value <= controls[0].live.max or
            len(starts) != 1 or starts[0].enabled or starts[0].actionable is not False or
            help_window.title != "Help" or help_window.visible or help_window.active):
        return None
    return {"progress": controls[0]}


def advance_installing_epoch(rows: list[dict[str, object]], *, nonce: str, ticks: int,
                             now: float, landmark: dict[str, object],
                             sample: dict[str, object]) -> bool:
    """Require continuous C rows; any B caller must clear rows before re-entry."""
    if not rows:
        rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                     "landmark": landmark, "sample": sample})
        return False
    first, prior = rows[0], rows[-1]
    if (landmark["controlRange"]["min"] != prior["landmark"]["controlRange"]["min"] or
            landmark["controlRange"]["max"] != prior["landmark"]["controlRange"]["max"] or
            landmark["dialogPtr"] != prior["landmark"]["dialogPtr"] or
            landmark["parentPtr"] != prior["landmark"]["parentPtr"]):
        rows[:] = [{"nonce": nonce, "ticks": ticks, "monotonic": now,
                    "landmark": landmark, "sample": sample}]
        return False
    # No later stage has been independently calibrated.  Within C, both the
    # guest ControlRecord and rendered bar must advance relative to the
    # immediately preceding authenticated C sample.
    forward = (landmark["controlRange"]["value"] >
               prior["landmark"]["controlRange"]["value"] and
               landmark["barSha256"] != prior["landmark"]["barSha256"])
    if (nonce == prior["nonce"] or ticks <= prior["ticks"] or
            now - first["monotonic"] < 10.0 or not forward):
        return False
    rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                 "landmark": landmark, "sample": sample})
    return True


def bank_observed_copy_checkpoint(artifacts: Path,
                                  rows: list[dict[str, object]]) -> dict[str, object]:
    """Write one immutable progress fact, detached from the live row accumulator."""
    checkpoint_path = artifacts / "observed-copy-progress-checkpoint.json"
    checkpoint = {"verdict": "VERIFIED_OBSERVED_COPY_PROGRESS",
                  "rows": json.loads(json.dumps(rows)), "actionsAfterStart": 0,
                  "installCompletion": "UNMEASURED"}
    with checkpoint_path.open("x") as handle:
        json.dump(checkpoint, handle, indent=2)
        handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"receipt": checkpoint, "path": str(checkpoint_path),
            "sha256": sha256(checkpoint_path)}


def freeze_observed_progress_once(artifacts: Path,
                                  banked: dict[str, object] | None,
                                  rows: list[dict[str, object]]) -> dict[str, object]:
    """Return an existing bank unchanged; only the first qualifying pair may create it."""
    return banked if banked is not None else bank_observed_copy_checkpoint(artifacts, rows)


def forward_watchdog_mark(previous: float, now: float, *, authenticated: bool) -> float:
    """Only a measured forward-work event may move the watchdog clock."""
    return now if authenticated else previous


def validate_stage_transition_semantics(source_receipt: dict[str, object],
                                        evidence: dict[str, Path]) -> dict[str, object]:
    """Reproduce A/B/C and bind the blank B rows to the recorded worker chronology."""
    samples = source_receipt.get("observed", [])
    if len(samples) != 8:
        raise JourneyError("stage-transition chronology does not contain eight samples")
    snapshots = [uidump.Snapshot(json.loads(
        evidence[f"observed-{ordinal}-rawUidump"].read_text()))
        for ordinal in range(1, 9)]
    a = copy_sheet_landmark(snapshots[3], evidence["observed-4-png"],
                            samples[3].get("appEvent"))
    c = installing_stage_landmark(snapshots[7], evidence["observed-8-png"],
                                  samples[7].get("appEvent"))
    if (a is None or c is None or
            a["controlRange"] != {"min": 0, "value": 0, "max": 395} or
            c["controlRange"] != {"min": 0, "value": 20, "max": 395}):
        raise JourneyError("stage-transition A/C controls do not reproduce")
    a_front, c_front = snapshots[3].front_window(), snapshots[7].front_window()
    a_control = [item for item in a_front.items if item.type == "control"]
    c_control = [item for item in c_front.items if item.type == "control"]
    cross_link = {
        "dialogPtr": vm_gate.window_ptr(snapshots[3], a_front),
        "parentPtr": vm_gate.window_ptr(snapshots[3], snapshots[3].windows[1]),
        "controlIndex": a_control[0].index if len(a_control) == 1 else None}
    if (len(c_control) != 1 or cross_link != {
            "dialogPtr": vm_gate.window_ptr(snapshots[7], c_front),
            "parentPtr": vm_gate.window_ptr(snapshots[7], snapshots[7].windows[1]),
            "controlIndex": c_control[0].index}):
        raise JourneyError("stage-transition A/C guest-owned identities differ")
    boot_text = evidence["run-boot.log"].read_text(errors="replace")
    app_rows = [(match.group(1), int(match.group(2))) for match in re.finditer(
        r"^\[APP\] frontApp='([^']+)' .* ticks=(\d+)$", boot_text, re.MULTILINE)]
    b_rows = []
    for ordinal in range(5, 8):
        snapshot, sample = snapshots[ordinal - 1], samples[ordinal - 1]
        worker = installer_worker_front_sheet_unobservable(snapshot)
        ticks = sample.get("ticks")
        nearby = {app for app, app_ticks in app_rows
                  if isinstance(ticks, int) and abs(app_ticks - ticks) <= 20}
        if (worker is None or sample.get("appEvent") is not None or
                "Mac OS Install" not in nearby or
                not nearby.intersection({"CleanupApp", "Installer Engine"})):
            raise JourneyError("stage-transition B lacks installer worker APP chronology")
        b_rows.append({"ordinal": ordinal, **worker, "nearbyApps": sorted(nearby)})
    return {"updating": a, "installingCandidate": c,
            "guestOwnedCrossLink": cross_link,
            "installerWorkerFrontSheetUnobservable": b_rows}


def produce_copy_sheet_calibration(source: Path, caller_sha256: str,
                                   destination: Path) -> dict[str, object]:
    identity, data = immutable_file_snapshot(source)
    if caller_sha256 != COPY_SHEET_SOURCE_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("copy-sheet source receipt differs from banked SHA-256")
    receipt = json.loads(data)
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                       "startOrInstall": 1, "retries": 0} and
            receipt.get("installCompletion") == "UNMEASURED"):
        raise JourneyError("copy-sheet source receipt semantic contract differs")
    sample = receipt["unexpected"]["sample"]
    root = Path(sample["rawUidump"]).parent
    second_identity, second_data = immutable_file_snapshot(COPY_SHEET_SECOND_SOURCE)
    if second_identity["sha256"] != COPY_SHEET_SECOND_SHA256:
        raise JourneyError("second organic copy-sheet receipt differs")
    second_receipt = json.loads(second_data)
    if not (second_receipt.get("verdict") == "INCONCLUSIVE" and
            second_receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            second_receipt.get("actions") == {"agree": 1, "disagree": 0,
                                              "startOrInstall": 1, "retries": 0} and
            second_receipt.get("installCompletion") == "UNMEASURED"):
        raise JourneyError("second organic copy-sheet semantic contract differs")
    second_sample = second_receipt["unexpected"]["sample"]
    second_root = Path(second_sample["rawUidump"]).parent
    specs = (
        ("control-395-source-receipt.json", source, caller_sha256),
        ("sheet-raw.json", Path(sample["rawUidump"]), COPY_SHEET_SOURCE_EVIDENCE["sheet-raw.json"]),
        ("sheet-text.txt", Path(sample["text"]), COPY_SHEET_SOURCE_EVIDENCE["sheet-text.txt"]),
        ("sheet.png", Path(sample["png"]), COPY_SHEET_SOURCE_EVIDENCE["sheet.png"]),
        ("boot.log", Path("/tmp/ss-slots/slot0/runs/20260830-075640.17507/boot.log"),
         COPY_SHEET_SOURCE_EVIDENCE["boot.log"]),
        ("host-exclusive.json", root / "host-exclusive.json",
         COPY_SHEET_SOURCE_EVIDENCE["host-exclusive.json"]),
        ("control-392-source-receipt.json", COPY_SHEET_SECOND_SOURCE,
         COPY_SHEET_SECOND_SHA256),
        ("control-392-sheet-raw.json", Path(second_sample["rawUidump"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet-raw.json"]),
        ("control-392-sheet-text.txt", Path(second_sample["text"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet-text.txt"]),
        ("control-392-sheet.png", Path(second_sample["png"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet.png"]),
        ("control-392-boot.log", Path("/tmp/ss-slots/slot0/runs/20260830-081421.34372/boot.log"),
         COPY_SHEET_SECOND_EVIDENCE["boot.log"]),
        ("control-392-host-exclusive.json", second_root / "host-exclusive.json",
         COPY_SHEET_SECOND_EVIDENCE["host-exclusive.json"]),
    )
    snapshots = []
    for name, path, digest in specs:
        before, payload = immutable_file_snapshot(path)
        if before["sha256"] != digest:
            raise JourneyError(f"copy-sheet source evidence differs: {name}")
        snapshots.append({"name": name, "source": path, "identity": before, "bytes": payload})
    raw_snapshot = uidump.Snapshot(json.loads(snapshots[1]["bytes"]))
    event = post_start_app_event(snapshots[4]["source"], raw_snapshot, after_ticks=1839)
    landmark = copy_sheet_landmark(raw_snapshot, snapshots[3]["source"], event)
    if landmark is None:
        raise JourneyError("copy-sheet source does not reproduce exact landmark")
    second_snapshot = uidump.Snapshot(json.loads(snapshots[7]["bytes"]))
    second_event = post_start_app_event(snapshots[10]["source"], second_snapshot,
                                        after_ticks=1901)
    second_landmark = copy_sheet_landmark(
        second_snapshot, snapshots[9]["source"], second_event)
    if second_landmark is None:
        raise JourneyError("second organic copy-sheet control does not reproduce landmark")
    with Image.open(snapshots[3]["source"]) as handle:
        first_pixels = handle.convert("RGB")
    with Image.open(snapshots[9]["source"]) as handle:
        second_pixels = handle.convert("RGB")
    if first_pixels.crop((0, 20, 640, 480)).tobytes() != \
            second_pixels.crop((0, 20, 640, 480)).tobytes():
        raise JourneyError("organic copy-sheet controls differ outside menu-bar clock")
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("copy-sheet source changed during custody")
    result = {"verdict": "INCONCLUSIVE", "sourceVerdict": "INCONCLUSIVE",
              "copySheetCalibration": {"verdict": "VERIFIED_COPY_SHEET_CALIBRATION",
                                       "controls": [landmark, second_landmark],
                                       "nonClockPixelsEqual": True,
                                       "comparisonBox": [0, 20, 640, 480], "actions": 0},
              "sourceReceiptSha256": caller_sha256,
              "variationReceiptSha256": COPY_SHEET_SECOND_SHA256,
              "ownedArtifacts": owned,
              "actions": {"startOrInstall": 0},
              "noForge": "offline custody/calibration only; no guest input or result write"}
    out = destination / "copy-sheet-calibration.json"
    with out.open("x") as handle:
        json.dump(result, handle, indent=2); handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result["receiptPath"], result["receiptSha256"] = str(out.resolve()), sha256(out)
    if not recheck_copy_sheet_calibration(out, result["receiptSha256"]):
        raise JourneyError("copy-sheet calibration failed immediate recheck")
    return result


def produce_stage_transition_calibration(source: Path, caller_sha256: str,
                                         destination: Path) -> dict[str, object]:
    """Own the A/B/C chronology without promoting it to completed copy or install."""
    root_identity, root_bytes = immutable_file_snapshot(source)
    if caller_sha256 != STAGE_TRANSITION_SOURCE_SHA256 or \
            root_identity["sha256"] != caller_sha256:
        raise JourneyError("stage-transition source differs from banked receipt")
    receipt = json.loads(root_bytes)
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-one-start-copy-discovery" and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                       "startOrInstall": 1, "retries": 0} and
            receipt.get("installCompletion") == "UNMEASURED" and
            receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            len(receipt.get("observed", [])) == 8):
        raise JourneyError("stage-transition source semantic contract differs")
    specs = [("source-receipt.json", source, caller_sha256)]
    for sample in receipt["observed"]:
        ordinal = sample["ordinal"]
        for key, digest_key in (("rawUidump", "rawSha256"), ("png", "pngSha256"),
                                ("text", None)):
            path = Path(sample[key])
            digest = sample[digest_key] if digest_key else sha256(path)
            specs.append((f"observed-{ordinal}-{key}", path, digest))
    run_root = Path("/tmp/ss-slots/slot0/runs/20260830-091054.62842")
    specs.extend((("run-boot.log", run_root / "boot.log",
                   "e14f2cbeb71b915a9b0c9a8b657b3de1a6ca5f585bf4e30e35e1b3b90880fb26"),
                  ("run-host-exclusive.json", Path(receipt["observed"][0]["rawUidump"]).parent /
                   "host-exclusive.json",
                   "0ad2c9809c3389f6ecad105b081db714ac09231ffff29784fd0703bc715a0a43")))
    for admission_name in ("preStartCalibrationAdmission", "oneStartControlAdmission",
                           "copySheetCalibrationAdmission"):
        admission = receipt.get(admission_name) or {}
        if admission.get("postCleanupValidation") != "VERIFIED":
            raise JourneyError(f"stage-transition {admission_name} was not revalidated")
        for row in admission.get("ownedArtifacts", []):
            specs.append((f"admission-{admission_name}-{row['name']}", Path(row["path"]),
                          row["identity"]["sha256"]))
    if len({name for name, _path, _digest in specs}) != len(specs):
        raise JourneyError("stage-transition dependency names are not unique")
    snapshots = []
    for name, path, expected in specs:
        identity, payload = immutable_file_snapshot(path)
        if identity["sha256"] != expected:
            raise JourneyError(f"stage-transition evidence differs: {name}")
        snapshots.append({"name": name, "source": path,
                          "identity": identity, "bytes": payload})
    semantics = validate_stage_transition_semantics(
        receipt, {row["name"]: row["source"] for row in snapshots})
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    fd = os.open(destination, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("stage-transition source changed during custody")
    result = {"verdict": "INCONCLUSIVE", "scope": "installer-stage-transition-calibration",
              "sourceReceiptSha256": caller_sha256,
              "stageCalibration": {"verdict": "VERIFIED_STAGE_TRANSITION_CALIBRATION",
                  **semantics,
                  "actions": 0, "cannotPromoteAlone": True},
              "actions": {"agree": 0, "disagree": 0, "startOrInstall": 0, "retries": 0},
              "sourceArtifactsSelfContained": True, "ownedArtifacts": owned,
              "noForge": "offline A/B/C custody only; no guest input or completion claim"}
    out = destination / "stage-transition-calibration.json"
    with out.open("x") as handle:
        json.dump(result, handle, indent=2); handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    fd = os.open(destination, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    result["receiptPath"], result["receiptSha256"] = str(out.resolve()), sha256(out)
    if not recheck_stage_transition_calibration(out, result["receiptSha256"], banked=False):
        raise JourneyError("stage-transition calibration failed immediate recheck")
    return result


def recheck_stage_transition_calibration(path: Path, caller_sha256: str, *,
                                         banked: bool = True) -> bool:
    try:
        identity, data = immutable_file_snapshot(path); receipt = json.loads(data)
        rows = receipt.get("ownedArtifacts", [])
        names = [row["name"] for row in rows]
        name_digest = hashlib.sha256(
            ("\n".join(sorted(names)) + "\n").encode()).hexdigest()
        evidence = {row["name"]: Path(row["path"]) for row in rows}
        source_receipt = json.loads(evidence["source-receipt.json"].read_text())
        semantics = validate_stage_transition_semantics(source_receipt, evidence)
        calibration = receipt.get("stageCalibration", {})
        return bool(identity["sha256"] == caller_sha256 and
            (not banked or caller_sha256 == STAGE_TRANSITION_BUNDLE_SHA256) and
            receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("sourceReceiptSha256") == STAGE_TRANSITION_SOURCE_SHA256 and
            receipt.get("stageCalibration", {}).get("verdict") ==
                "VERIFIED_STAGE_TRANSITION_CALIBRATION" and
            calibration.get("actions") == 0 and
            calibration.get("cannotPromoteAlone") is True and
            all(calibration.get(key) == value for key, value in semantics.items()) and
            receipt.get("actions") == {"agree": 0, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            len(rows) == 88 and len(set(names)) == 88 and
            name_digest == STAGE_TRANSITION_NAMES_SHA256 and
            all(immutable_file_identity(Path(row["path"])) == row["identity"] for row in rows))
    except (OSError, KeyError, IndexError, AttributeError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_stage_transition_calibration(path: Path,
                                          caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or \
            not recheck_stage_transition_calibration(path, caller_sha256):
        raise JourneyError("stage-transition calibration is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("stage-transition dependency changed")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_stage_transition_calibration(bundle: dict[str, object],
                                     artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"stage-transition-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"]); handle.flush(); os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    fd = os.open(artifacts, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_stage_transition(provenance: dict[str, object] | None) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and
                    provenance.get("callerSha256") == STAGE_TRANSITION_BUNDLE_SHA256 and
                    len(rows) == 89 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


def recheck_copy_sheet_calibration(path: Path, caller_sha256: str) -> bool:
    try:
        identity, data = immutable_file_snapshot(path)
        receipt = json.loads(data)
        expected = {"control-395-source-receipt.json": COPY_SHEET_SOURCE_SHA256,
                    **COPY_SHEET_SOURCE_EVIDENCE,
                    "control-392-source-receipt.json": COPY_SHEET_SECOND_SHA256,
                    **{f"control-392-{name}": digest
                       for name, digest in COPY_SHEET_SECOND_EVIDENCE.items()}}
        return bool(identity["sha256"] == caller_sha256 and
            receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("copySheetCalibration", {}).get("verdict") ==
                "VERIFIED_COPY_SHEET_CALIBRATION" and
            receipt.get("copySheetCalibration", {}).get("actions") == 0 and
            receipt.get("copySheetCalibration", {}).get("nonClockPixelsEqual") is True and
            receipt.get("sourceReceiptSha256") == COPY_SHEET_SOURCE_SHA256 and
            receipt.get("variationReceiptSha256") == COPY_SHEET_SECOND_SHA256 and
            receipt.get("copySheetCalibration", {}).get("comparisonBox") ==
                [0, 20, 640, 480] and
            len(receipt.get("copySheetCalibration", {}).get("controls", [])) == 2 and
            [row.get("controlRange") for row in
             receipt.get("copySheetCalibration", {}).get("controls", [])] == [
                {"min": 0, "value": 0, "max": 395},
                {"min": 0, "value": 0, "max": 392}] and
            receipt.get("actions", {}).get("startOrInstall") == 0 and
            {row["name"]: row["identity"]["sha256"]
             for row in receipt["ownedArtifacts"]} == expected and
            all(immutable_file_identity(Path(row["path"])) == row["identity"]
                for row in receipt["ownedArtifacts"]))
    except (OSError, KeyError, TypeError, ValueError, json.JSONDecodeError, JourneyError):
        return False


def validate_copy_sheet_calibration(path: Path, caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or not recheck_copy_sheet_calibration(
            path, caller_sha256):
        raise JourneyError("copy-sheet calibration bundle is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("copy-sheet calibration dependency changed")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_copy_sheet_calibration(bundle: dict[str, object], artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"copy-sheet-calibration-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"]); handle.flush(); os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_copy_sheet(provenance: dict[str, object]) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and len(rows) == 13 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


def admitted_copy_sheet_landmark(snapshot, png: Path,
                                 app_event: dict[str, object] | None,
                                 provenance: dict[str, object] | None) -> \
        dict[str, object] | None:
    """Expose the measured sheet to a live run only through owned calibration."""
    if provenance is None or not recheck_owned_copy_sheet(provenance):
        return None
    return copy_sheet_landmark(snapshot, png, app_event)


def copy_sheet_landmark(snapshot, png: Path,
                        app_event: dict[str, object] | None) -> dict[str, object] | None:
    """Bind the measured 9.2.1 driver-update sheet that Backend A renders textless."""
    front = snapshot.front_window()
    if (front is None or not front.is_dialog or not front.active or not front.visible or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [124, 214, 514, 284] or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [118, 208, 521, 291] or
            app_event is None or app_event.get("frontApp") != "Mac OS Install" or
            app_event.get("modal") != 1 or len(snapshot.windows) != 3):
        return None
    parent = snapshot.windows[1]
    help_window = snapshot.windows[2]
    cancel = [item for item in front.items if item.type == "button"]
    progress = [item for item in front.items if item.type == "control"]
    parent_start = [item for item in parent.items
                    if item.type == "button" and item.text == "Start"]
    actionable = [item.text for window in snapshot.windows for item in window.items
                  if item.actionable is True]
    if (parent.title != "Install Mac OS 9.2.1" or not parent.visible or parent.active or
            [parent.content_bounds.left, parent.content_bounds.top,
             parent.content_bounds.right, parent.content_bounds.bottom] != [66, 108, 572, 406] or
            len(cancel) != 1 or cancel[0].text != "Cancel" or
            cancel[0].actionable is not True or
            [cancel[0].rect.left, cancel[0].rect.top,
             cancel[0].rect.right, cancel[0].rect.bottom] != [436, 242, 506, 264] or
            actionable != ["Cancel"] or len(progress) != 1 or
            [progress[0].rect.left, progress[0].rect.top,
             progress[0].rect.right, progress[0].rect.bottom] != [133, 249, 423, 261] or
            progress[0].live is None or progress[0].live.source != "ControlRecord" or
            not progress[0].live.visible or
            not isinstance(progress[0].live.min, int) or
            isinstance(progress[0].live.min, bool) or progress[0].live.min != 0 or
            not isinstance(progress[0].live.max, int) or
            isinstance(progress[0].live.max, bool) or
            not 0 < progress[0].live.max <= 32767 or
            not isinstance(progress[0].live.value, int) or
            isinstance(progress[0].live.value, bool) or
            not progress[0].live.min <= progress[0].live.value <= progress[0].live.max or
            len(parent_start) != 1 or
            parent_start[0].enabled or parent_start[0].actionable is not False or
            not help_window.title == "Help" or
            help_window.visible or help_window.active):
        return None
    with Image.open(png) as handle:
        frame = handle.convert("RGB")
    if frame.size != (640, 480):
        return None
    crops = {name: hashlib.sha256(frame.crop(box).tobytes()).hexdigest()
             for name, (box, _digest) in COPY_SHEET_STATIC_CROPS.items()}
    if any(crops[name] != expected
           for name, (_box, expected) in COPY_SHEET_STATIC_CROPS.items()):
        return None
    bar_sha = hashlib.sha256(frame.crop(COPY_SHEET_BAR_BOX).tobytes()).hexdigest()
    return {"kind": "UPDATING_APPLE_HARD_DISK_DRIVERS", "staticCrops": crops,
            "barBox": list(COPY_SHEET_BAR_BOX), "barSha256": bar_sha,
            "controlRange": {"min": progress[0].live.min,
                             "value": progress[0].live.value,
                             "max": progress[0].live.max},
            "statusTextFromPixels": "Updating Apple hard disk drivers",
            "etaTextFromPixels": "Estimated Time Remaining: About 7 minutes"}


def advance_copy_sheet(rows: list[dict[str, object]], *,
                       nonce: str, ticks: int, now: float,
                       landmark: dict[str, object], sample: dict[str, object]) -> bool:
    """Require two fresh sheet frames ten seconds apart with organic bar movement."""
    if not rows:
        rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                     "landmark": landmark, "sample": sample})
        return False
    if (landmark["controlRange"]["min"] !=
            rows[0]["landmark"]["controlRange"]["min"] or
            landmark["controlRange"]["max"] !=
            rows[0]["landmark"]["controlRange"]["max"]):
        rows[:] = [{"nonce": nonce, "ticks": ticks, "monotonic": now,
                    "landmark": landmark, "sample": sample}]
        return False
    if (nonce == rows[-1]["nonce"] or ticks <= rows[-1]["ticks"] or
            now - rows[0]["monotonic"] < 10.0 or
            landmark["barSha256"] == rows[0]["landmark"]["barSha256"]):
        return False
    rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                 "landmark": landmark, "sample": sample})
    return True


def retention_progress_key(progress: object) -> str:
    """Make observer dedup state hashable without changing retained evidence."""
    def require_string_keys(value: object, active: set[int]) -> None:
        if not isinstance(value, (dict, list, tuple)):
            return
        marker = id(value)
        if marker in active:
            raise JourneyError("post-Start progress signature contains a cycle")
        active.add(marker)
        try:
            if isinstance(value, dict):
                if any(not isinstance(key, str) for key in value):
                    raise JourneyError(
                        "post-Start progress signature contains a non-string dictionary key")
                children = value.values()
            else:
                children = value
            for child in children:
                require_string_keys(child, active)
        finally:
            active.remove(marker)

    require_string_keys(progress, set())
    try:
        return json.dumps(progress, sort_keys=True, separators=(",", ":"),
                          ensure_ascii=True, allow_nan=False)
    except (TypeError, ValueError) as exc:
        raise JourneyError(f"post-Start progress signature is not canonical JSON: {exc}") from exc


def _exact_one_start_contract(receipt: dict[str, object]) -> bool:
    usb = receipt.get("usbButtonTransitions", {})
    return bool(
        receipt.get("verdict") == "INCONCLUSIVE" and
        receipt.get("scope") == "installer-one-start-copy-discovery" and
        receipt.get("copyPhase") == {
            "verdict": "INCONCLUSIVE", "uiVerdict": "INCONCLUSIVE",
            "ioVerdict": "INCONCLUSIVE",
            "reason": "first copy frontier only; install completion unmeasured"} and
        receipt.get("actions") == {"agree": 1, "disagree": 0,
                                    "startOrInstall": 1, "retries": 0} and
        usb.get("beforeStart") == {"in": 10, "out": 10, "coalesced": 0,
            "overflow": 0, "hostSelected": 1, "hostMotion": 16,
            "hostButtons": 10, "hostLockFailures": 0} and
        usb.get("after") == {"in": 12, "out": 12, "coalesced": 0,
            "overflow": 0, "hostSelected": 1, "hostMotion": 20,
            "hostButtons": 12, "hostLockFailures": 0} and
        usb.get("delta") == {"in": 2, "out": 2, "coalesced": 0,
            "overflow": 0, "hostSelected": 0, "hostMotion": 4,
            "hostButtons": 2, "hostLockFailures": 0} and
        usb.get("verdict") == "VERIFIED" and
        receipt.get("installCompletion") == "UNMEASURED" and
        receipt.get("shutdown") == {"authenticPowerdown": False,
            "processStopped": True, "dumpDone": True,
            "method": "lease-scoped wrapper termination",
            "reason": "progress/modal/opaque state is unsafe for guest shutdown"} and
        receipt.get("noForge") ==
            "one Start only; no progress, device, completion, or result state written")


def produce_one_start_control_bundle(source: Path, caller_sha256: str,
                                     destination: Path) -> dict[str, object]:
    """Own the stopped one-Start control without following its historical paths."""
    identity, data = immutable_file_snapshot(source)
    if caller_sha256 != ONE_START_RECEIPT_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("one-Start source receipt differs from banked SHA-256")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid one-Start source receipt: {exc}") from exc
    if not _exact_one_start_contract(receipt):
        raise JourneyError("one-Start source semantic contract differs")
    snapshots = []
    for name, expected in ONE_START_CONTROL_OWNED.items():
        path = source if name == "receipt.json" else source.parent / f"one-start-control-{name}"
        row_identity, payload = immutable_file_snapshot(path)
        if row_identity["sha256"] != expected:
            raise JourneyError(f"preserved one-Start control differs: {name}")
        snapshots.append({"name": name, "source": path,
                          "identity": row_identity, "bytes": payload})
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("one-Start source changed during ownership transfer")
    bundle = {
        "verdict": "INCONCLUSIVE", "scope": "one-start-control-custody",
        "sourceReceiptSha256": ONE_START_RECEIPT_SHA256,
        "oneStartControl": {"verdict": "VERIFIED_CONTROL",
                            "sourceActions": {"agree": 1, "disagree": 0,
                                              "startOrInstall": 1, "retries": 0}},
        "actions": {"agree": 0, "disagree": 0, "startOrInstall": 0, "retries": 0},
        "sourceArtifactsSelfContained": True, "ownedArtifacts": owned,
        "noForge": "offline custody only; performs no guest input or result write",
    }
    out = destination / "one-start-control-bundle.json"
    with out.open("x", encoding="utf-8") as handle:
        json.dump(bundle, handle, indent=2)
        handle.write("\n")
        handle.flush()
        os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result = dict(bundle)
    result.update(receiptPath=str(out.resolve()), receiptSha256=sha256(out))
    if not recheck_one_start_control_bundle(out, result["receiptSha256"],
                                            require_banked_sha=False):
        raise JourneyError("owned one-Start control failed immediate recheck")
    return result


def recheck_one_start_control_bundle(path: Path, caller_sha256: str, *,
                                     require_banked_sha: bool = True) -> bool:
    try:
        identity, data = immutable_file_snapshot(path)
        if identity["sha256"] != caller_sha256 or (require_banked_sha and
                caller_sha256 != ONE_START_CONTROL_BUNDLE_SHA256):
            return False
        receipt = json.loads(data)
        if not (receipt.get("verdict") == "INCONCLUSIVE" and
                receipt.get("scope") == "one-start-control-custody" and
                receipt.get("sourceReceiptSha256") == ONE_START_RECEIPT_SHA256 and
                receipt.get("oneStartControl", {}).get("verdict") == "VERIFIED_CONTROL" and
                receipt.get("actions") == {"agree": 0, "disagree": 0,
                                            "startOrInstall": 0, "retries": 0} and
                receipt.get("sourceArtifactsSelfContained") is True and
                receipt.get("noForge") ==
                    "offline custody only; performs no guest input or result write"):
            return False
        rows = receipt.get("ownedArtifacts", [])
        if (len(rows) != len(ONE_START_CONTROL_OWNED) or
                len({row["name"] for row in rows}) != len(rows) or
                {row["name"]: row["identity"]["sha256"] for row in rows} !=
                ONE_START_CONTROL_OWNED):
            return False
        if any(immutable_file_identity(Path(row["path"])) != row["identity"] for row in rows):
            return False
        source_receipt = next(row for row in rows if row["name"] == "receipt.json")
        source_payload = json.loads(Path(source_receipt["path"]).read_text())
        return _exact_one_start_contract(source_payload)
    except (OSError, StopIteration, KeyError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_one_start_control_bundle(path: Path,
                                      caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or \
            caller_sha256 != ONE_START_CONTROL_BUNDLE_SHA256 or \
            not recheck_one_start_control_bundle(path, caller_sha256):
        raise JourneyError("one-Start control bundle is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "bundle.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("one-Start bundle owned dependency differs")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def validate_one_start_receipt(path: Path, caller_sha256: str) -> dict[str, object]:
    """Legacy exact-source validator; calibration production never follows these paths."""
    identity, data = immutable_file_snapshot(path)
    if caller_sha256 != ONE_START_RECEIPT_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("one-Start receipt differs from banked caller SHA-256")
    receipt = json.loads(data)
    if not _exact_one_start_contract(receipt):
        raise JourneyError("one-Start receipt semantic contract differs")
    paths = []
    for row in receipt["preStartCalibrationAdmission"]["ownedArtifacts"]:
        paths.append((f"calibration-{row['name']}", Path(row["path"]),
                      row["identity"]["sha256"]))
    for name, source in (("prepress-ui", receipt["prepress"]["rawUidump"]),
                         ("prepress-png", receipt["prepress"]["png"]),
                         ("held-start-png", receipt["heldStart"]["png"])):
        source_path = Path(source)
        paths.append((name, source_path, ONE_START_BANKED_EVIDENCE[name]))
    for sample in receipt.get("observed", []):
        for key in ("rawUidump", "text", "png"):
            source_path = Path(sample[key])
            name = f"observed-{sample['ordinal']}-{key}"
            paths.append((name, source_path, ONE_START_BANKED_EVIDENCE[name]))
    run_root = Path("/tmp/ss-slots/slot0/runs/20260830-072121.99563")
    paths.extend((
        ("run-boot.log", run_root / "boot.log", ONE_START_BANKED_EVIDENCE["run-boot.log"]),
        ("run-host-exclusive.json", path.parent / "host-exclusive.json",
         ONE_START_BANKED_EVIDENCE["run-host-exclusive.json"]),
    ))
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for name, source, expected_sha256 in paths:
        actual, payload = immutable_file_snapshot(source)
        if actual["sha256"] != expected_sha256:
            raise JourneyError(f"one-Start owned evidence changed: {name}")
        snapshots.append({"name": name, "identity": actual, "bytes": payload})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_one_start_receipt(bundle: dict[str, object], artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"one-start-control-{row['name']}"
        destination.parent.mkdir(parents=True, exist_ok=True)
        with destination.open("xb") as handle:
            handle.write(row["bytes"])
            handle.flush()
            os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_one_start(provenance: dict[str, object]) -> bool:
    try:
        return (provenance.get("verdict") == "VERIFIED_CONTROL" and
                provenance.get("callerSha256") == ONE_START_CONTROL_BUNDLE_SHA256 and
                len(provenance["ownedArtifacts"]) == 29 and
                all(immutable_file_identity(Path(row["path"])) == row["identity"]
                    for row in provenance["ownedArtifacts"]))
    except (KeyError, OSError, TypeError, JourneyError):
        return False


def observe_one_start_copy(vnc: Vnc, ui: Path, proc: subprocess.Popen[str],
                           artifacts: Path, boot_log: Path,
                           prestart_rows: list[tuple[object, ...]],
                           calibration_provenance: dict[str, object], *,
                           observation_seconds: float = 60.0,
                           one_start_provenance: dict[str, object] | None = None,
                           copy_sheet_provenance: dict[str, object] | None = None,
                           stage_transition_provenance: dict[str, object] | None = None,
                           stopped_target: Path | None = None,
                           terminal_observation_seconds: float = 3300.0,
                           forward_watchdog_seconds: float = 300.0) -> dict[str, object]:
    """Issue one calibrated Start and retain, but never steer, the first frontier."""
    if (len(prestart_rows) != 2 or
            not all(exact_prestart_snapshot(row[2], Path(row[4]))
                    for row in prestart_rows) or
            prestart_rows[0][0] == prestart_rows[1][0] or
            not prestart_rows[1][1] > prestart_rows[0][1] or
            not recheck_owned_prestart_calibration(calibration_provenance)):
        raise JourneyError("live preStart state differs from owned calibration")

    # A fresh snapshot after a three-second pointer settle prevents a stale item
    # reference from turning the one permitted action into an unbounded click.
    raw_pointer(vnc, 515, 384)
    time.sleep(3.0)
    prepress = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
    (artifacts / "installer-start-prepress-ui.json").write_text(
        json.dumps(prepress.raw, indent=2) + "\n")
    prepress_png = artifacts / "installer-start-prepress.png"
    vnc.capture(str(prepress_png))
    cursor_relocation = validate_prestart_cursor_relocation(
        Path(prestart_rows[-1][4]), prepress_png)
    prepress_nonce, prepress_ticks = prepress.nonce, prepress.raw.get("ticks")
    prepress_event = recent_modal_app_event(
        boot_log, prepress, expected_modal=0, max_age_ticks=300)
    if (not exact_prestart_structure(prepress) or
            not isinstance(prepress_nonce, str) or not prepress_nonce or
            prepress_nonce in {row[0] for row in prestart_rows} or
            not isinstance(prepress_ticks, int) or isinstance(prepress_ticks, bool) or
            prepress_ticks <= prestart_rows[-1][1] or prepress_event is None):
        raise JourneyError("fresh Start prepress state differs from calibration")
    front = prepress.front_window()
    start = uidump.find_item(front, type="button", text="Start")
    if (front is None or start.index != 6 or not start.enabled or
            start.actionable is not True or start.live_state != "live" or start.hidden or
            [start.rect.left, start.rect.top, start.rect.right, start.rect.bottom] !=
                [470, 374, 560, 394] or list(start.rect.center) != [515, 384]):
        raise JourneyError("reacquired Start control differs from calibration")
    held_png = artifacts / "installer-start-held.png"
    vnc.held_click_capture(515, 384, str(held_png), settle=0.0, hold=0.35)

    if one_start_provenance is not None and not recheck_owned_one_start(one_start_provenance):
        raise JourneyError("owned one-Start control failed before observation")
    sheet_control_valid = (copy_sheet_provenance is not None and
                           recheck_owned_copy_sheet(copy_sheet_provenance))
    if one_start_provenance is not None and not sheet_control_valid:
        raise JourneyError("owned copy-sheet calibration failed before observation")
    stage_control_valid = (stage_transition_provenance is not None and
                           recheck_owned_stage_transition(stage_transition_provenance))
    if stage_transition_provenance is not None and not stage_control_valid:
        raise JourneyError("owned A/B/C stage calibration failed before observation")
    retained, seen, transitions = [], set(), []
    last_retained_at = 0.0
    stable, previous = [], None
    sheet_rows: list[dict[str, object]] = []
    installing_rows: list[dict[str, object]] = []
    observed_progress_checkpoint = None
    terminal_candidate = None
    last_forward_at = time.monotonic()
    target_io_observations: list[dict[str, int]] = []
    target_marker = None
    if stopped_target is not None:
        target_stat = stopped_target.stat()
        target_marker = (target_stat.st_size, target_stat.st_mtime_ns)
    unexpected = None
    deadline = time.monotonic() + observation_seconds
    while time.monotonic() < deadline:
        try:
            snapshot = uidump.snapshot(ui, timeout=SNAPSHOT_TIMEOUT)
        except TimeoutError:
            time.sleep(0.25)
            continue
        ordinal = len(retained) + 1
        png = artifacts / f"installer-copy-observed-{ordinal}.png"
        vnc.capture(str(png))
        raw_bytes = json.dumps(snapshot.raw, indent=2).encode() + b"\n"
        png_digest = sha256(png)
        app_event = post_start_app_event(boot_log, snapshot, after_ticks=prepress_ticks)
        sheet = admitted_copy_sheet_landmark(
            snapshot, png, app_event, copy_sheet_provenance)
        installing = (installing_stage_landmark(snapshot, png, app_event)
                      if stage_control_valid else None)
        worker = (installer_worker_front_sheet_unobservable(snapshot)
                  if stage_control_valid else None)
        # Any intervening state—including a structurally similar sheet whose
        # static pixels drifted—breaks continuity.  A later A cannot complete
        # an earlier A across B.
        if sheet is None:
            sheet_rows = []
        if installing is None:
            installing_rows = []
        state = "INSTALLER_INSTALLING_STAGE" if installing is not None else \
            "INSTALLER_COPY_SHEET" if sheet is not None else \
            "INSTALLER_WORKER_FRONT_SHEET_UNOBSERVABLE" if worker is not None else \
            post_start_state(snapshot, app_event)
        progress = installing if installing is not None else \
            sheet if sheet is not None else copy_progress_signature(snapshot)
        # Sheet landmarks are evidence dictionaries.  Canonicalize only the
        # retention/dedup key; samples and receipts retain the original object.
        signature = (state, retention_progress_key(progress), png_digest)
        now = time.monotonic()
        if observed_progress_checkpoint is not None and stopped_target is not None:
            target_stat = stopped_target.stat()
            marker = (target_stat.st_size, target_stat.st_mtime_ns)
            if marker != target_marker:
                target_marker = marker
                target_io_observations.append({"size": marker[0], "mtimeNs": marker[1]})
        # Nonce/ticks change on every poll.  Retain semantic/pixel transitions
        # immediately and a periodic sample otherwise, bounding a 105-second
        # zero-input observation while preserving its first and latest state.
        state_changed = not transitions or transitions[-1]["state"] != state
        if state_changed or signature not in seen or now - last_retained_at >= 10.0:
            seen.add(signature)
            last_retained_at = now
            raw = artifacts / f"installer-copy-observed-{ordinal}-ui.json"
            text_path = artifacts / f"installer-copy-observed-{ordinal}-ui.txt"
            raw.write_bytes(raw_bytes)
            text_path.write_text(snapshot.render() + "\n")
            retained.append({"ordinal": ordinal, "rawUidump": str(raw),
                             "text": str(text_path), "png": str(png),
                             "rawSha256": sha256(raw), "pngSha256": png_digest,
                             "nonce": snapshot.nonce, "ticks": snapshot.raw.get("ticks"),
                             "appEvent": app_event, "copySheetLandmark": sheet,
                             "installingStageLandmark": installing,
                             "workerFrontSheetUnobservable": worker})
        else:
            png.unlink()
        if state_changed:
            transitions.append({"state": state, "sample": retained[-1]})
        front_now = snapshot.front_window()
        buttons = ([item.text for item in front_now.items
                    if item.type == "button" and item.actionable is True]
                   if front_now is not None else [])
        if observed_progress_checkpoint is not None and buttons in (["Quit"], ["Restart"]):
            terminal_candidate = {"verdict": "CANDIDATE_TERMINAL_UI",
                                  "buttons": buttons, "sample": retained[-1]}
            break
        if state in ("MODAL_AFTER_START", "DIALOG_AFTER_START"):
            unexpected = {"reason": state,
                          "sample": retained[-1] if retained else None}
            break
        nonce, ticks = snapshot.nonce, snapshot.raw.get("ticks")
        fresh = (isinstance(nonce, str) and bool(nonce) and
                 isinstance(ticks, int) and not isinstance(ticks, bool) and
                 ticks > prepress_ticks and nonce != prepress_nonce)
        if sheet is not None and fresh:
            if advance_copy_sheet(sheet_rows, nonce=nonce, ticks=ticks,
                                  now=now, landmark=sheet, sample=retained[-1]):
                stable = [(row["nonce"], row["ticks"], row["landmark"])
                          for row in sheet_rows]
                if stage_transition_provenance is None:
                    break
            time.sleep(1.0 if state_changed else 5.0)
            continue
        if installing is not None and fresh:
            advanced = advance_installing_epoch(
                installing_rows, nonce=nonce, ticks=ticks, now=now,
                landmark=installing, sample=retained[-1])
            if advanced and observed_progress_checkpoint is None:
                stable = [(row["nonce"], row["ticks"], row["landmark"])
                          for row in installing_rows]
                observed_progress_checkpoint = freeze_observed_progress_once(
                    artifacts, observed_progress_checkpoint, installing_rows)
                deadline = now + terminal_observation_seconds
                last_forward_at = forward_watchdog_mark(
                    last_forward_at, now, authenticated=True)
            elif advanced:
                last_forward_at = forward_watchdog_mark(
                    last_forward_at, now, authenticated=True)
            if observed_progress_checkpoint is not None:
                if now - last_forward_at >= forward_watchdog_seconds:
                    terminal_candidate = {"verdict": "INCONCLUSIVE",
                                          "reason": "five-minute forward-work watchdog"}
                    break
                if len(retained) > 2048 or sum(
                        Path(row[key]).stat().st_size for row in retained
                        for key in ("rawUidump", "text", "png")) > 1_073_741_824 or \
                        shutil.disk_usage(artifacts).free < 2_147_483_648:
                    terminal_candidate = {"verdict": "INCONCLUSIVE",
                                          "reason": "observer artifact/free-space cap"}
                    break
            time.sleep(1.0 if state_changed else 5.0)
            continue
        if observed_progress_checkpoint is not None:
            if now - last_forward_at >= forward_watchdog_seconds:
                terminal_candidate = {"verdict": "INCONCLUSIVE",
                                      "reason": "five-minute forward-work watchdog"}
                break
            if len(retained) > 2048 or sum(
                    Path(row[key]).stat().st_size for row in retained
                    for key in ("rawUidump", "text", "png")) > 1_073_741_824 or \
                    shutil.disk_usage(artifacts).free < 2_147_483_648:
                terminal_candidate = {"verdict": "INCONCLUSIVE",
                                      "reason": "observer artifact/free-space cap"}
                break
            time.sleep(1.0 if state_changed else 5.0)
            continue
        if progress is not None and fresh and previous == progress and stable and \
                nonce != stable[-1][0] and ticks > stable[-1][1]:
            stable.append((nonce, ticks, progress))
            break
        stable = [(nonce, ticks, progress)] if progress is not None and fresh else []
        previous = progress
        time.sleep(0.25)

    # Stop/Cancel/progress and opaque states are not safe guest-shutdown frontiers.
    # Terminate only this lease-owned wrapper; do not click any newly exposed control.
    proc.terminate()
    proc.wait(timeout=30.0)
    if observed_progress_checkpoint is not None:
        checkpoint_path = Path(observed_progress_checkpoint["path"])
        checkpoint_identity, checkpoint_bytes = immutable_file_snapshot(checkpoint_path)
        if (checkpoint_identity["sha256"] != observed_progress_checkpoint["sha256"] or
                json.loads(checkpoint_bytes) != observed_progress_checkpoint["receipt"]):
            raise JourneyError("immutable observed-copy checkpoint changed after banking")
    stopped_catalog = None
    if stopped_target is not None:
        try:
            target_receipt, prerequisite = stopped_target_evidence(stopped_target)
            stopped_catalog = {"verdict": "CANDIDATE_STOPPED_TARGET_FACTS",
                               "target": target_receipt,
                               "memoryPrerequisite": prerequisite}
        except (OSError, KeyError, TypeError, ValueError, JourneyError) as exc:
            stopped_catalog = {"verdict": "INCONCLUSIVE", "reason": str(exc)}
    final_text = boot_log.read_text(errors="replace")
    before_start_usb = {**EXACT_ZERO_ACTION_USB, "in": 10, "out": 10,
                        "hostMotion": 16, "hostButtons": 10}
    try:
        usb_after = parse_usb_button_transitions(final_text)
        usb_delta = validate_single_usb_button_transition(before_start_usb, usb_after)
        usb_verdict = "VERIFIED" if (
            usb_after["in"] == 12 and usb_after["out"] == 12 and
            usb_after["hostButtons"] == 12 and usb_after["hostMotion"] >= 16
        ) else "INCONCLUSIVE"
    except JourneyError as exc:
        usb_after, usb_delta, usb_verdict = ({"error": str(exc)}, None, "INCONCLUSIVE")
    try:
        io = copy_io_delta(final_text,
            ata_baseline=(ONE_START_ATA_CONTROL if one_start_provenance is not None
                          else ATA_SLAVE_BASELINE),
            atapi_baseline=(ONE_START_ATAPI_CONTROL if one_start_provenance is not None
                            else ATAPI_COPY_BASELINE))
    except JourneyError as exc:
        io = {"verdict": "INCONCLUSIVE", "reason": str(exc)}
    io.update({"role": "CORROBORATIVE_ONLY",
               "cannotPromoteWithout": ["VERIFIED_OBSERVED_COPY_PROGRESS",
                                         "USB10_TO_12"]})
    control_valid = (one_start_provenance is None or
                     recheck_owned_one_start(one_start_provenance))
    sheet_control_valid = (copy_sheet_provenance is not None and
                           recheck_owned_copy_sheet(copy_sheet_provenance))
    ui_verdict = ("VERIFIED_OBSERVED_COPY_PROGRESS" if
                  observed_progress_checkpoint is not None and sheet_control_valid and
                  stage_control_valid
                  else "INCONCLUSIVE")
    nested = ("VERIFIED_OBSERVED_COPY_PHASE" if
              ui_verdict == "VERIFIED_OBSERVED_COPY_PROGRESS" and
              io.get("verdict") == "VERIFIED_COPY_IO" and usb_verdict == "VERIFIED" and
              recheck_owned_prestart_calibration(calibration_provenance) and control_valid and
              sheet_control_valid
              and stage_control_valid
              else "INCONCLUSIVE")
    return {"verdict": "INCONCLUSIVE", "scope": "installer-one-start-copy-discovery",
            "copyPhase": {"verdict": nested, "uiVerdict": ui_verdict,
                          "ioVerdict": io.get("verdict"),
                          "reason": "first copy frontier only; install completion unmeasured"},
            "preStartCalibrationAdmission": {**calibration_provenance,
                "postCleanupValidation": ("VERIFIED" if
                    recheck_owned_prestart_calibration(calibration_provenance) else "INVALID")},
            "prepress": {"rawUidump": str(artifacts / "installer-start-prepress-ui.json"),
                         "png": str(prepress_png), "index": 6,
                         "rect": [470, 374, 560, 394], "center": [515, 384],
                         "settleSeconds": 3.0, "nonce": prepress_nonce,
                         "ticks": prepress_ticks, "modalZeroAppEvent": prepress_event,
                         "cursorRelocation": cursor_relocation},
            "heldStart": {"png": str(held_png), "settleSeconds": 0.0,
                          "holdSeconds": 0.35},
            "observed": retained,
            "transitions": transitions,
            "oneStartControlAdmission": (None if one_start_provenance is None else {
                **one_start_provenance,
                "postCleanupValidation": "VERIFIED" if control_valid else "INVALID"}),
            "copySheetCalibrationAdmission": (None if copy_sheet_provenance is None else {
                **copy_sheet_provenance,
                "postCleanupValidation": "VERIFIED" if sheet_control_valid else "INVALID"}),
            "stageTransitionCalibrationAdmission": (
                None if stage_transition_provenance is None else {
                    **stage_transition_provenance,
                    "postCleanupValidation": "VERIFIED" if
                        recheck_owned_stage_transition(stage_transition_provenance) else "INVALID"}),
            "observationOutcome": (unexpected["reason"] if unexpected else
                "terminal-candidate" if terminal_candidate and
                    terminal_candidate.get("verdict") == "CANDIDATE_TERMINAL_UI" else
                "verified-observed-copy-progress" if observed_progress_checkpoint else
                "bounded-timeout"),
            "stableProgress": {
                "count": len(stable), "nonces": [row[0] for row in stable],
                "ticks": [row[1] for row in stable],
                "copySheet": {"requiredSeparationSeconds": 10.0,
                    "barChanged": (len(sheet_rows) == 2 and
                        sheet_rows[0]["landmark"]["barSha256"] !=
                        sheet_rows[1]["landmark"]["barSha256"]),
                    "separationSeconds": (sheet_rows[1]["monotonic"] -
                        sheet_rows[0]["monotonic"] if len(sheet_rows) == 2 else None),
                    "rows": sheet_rows}},
            "unexpected": unexpected,
            "observedCopyProgressCheckpoint": observed_progress_checkpoint,
            "terminalCandidate": terminal_candidate,
            "targetWriteObservations": {
                "role": "CORROBORATIVE_ONLY_NOT_WATCHDOG_OR_COPY_ACCEPTANCE",
                "rows": target_io_observations},
            "stoppedTargetEvidence": stopped_catalog,
            "actions": {"agree": 1, "disagree": 0,
                        "startOrInstall": 1, "retries": 0},
            "usbButtonTransitions": {"beforeStart": before_start_usb,
                "after": usb_after, "delta": usb_delta,
                "expectedButtonCounters": {"in": 12, "out": 12, "hostButtons": 12},
                "verdict": usb_verdict},
            "deviceDelta": io,
            "shutdown": {"authenticPowerdown": False,
                         "processStopped": proc.poll() is not None,
                         "dumpDone": "[DUMP-DONE]" in final_text,
                         "method": "lease-scoped wrapper termination",
                         "reason": "progress/modal/opaque state is unsafe for guest shutdown"},
            "installCompletion": "UNMEASURED",
            "noForge": "one Start only; no progress, device, completion, or result state written"}


def advance_held_post_convergence(state: dict[str, object], *, nonce: str,
                                  ticks: int, signature: object,
                                  sample: object) -> bool:
    rows = state.get("rows", [])
    if (state.get("previous") == signature and rows and
            nonce != rows[-1][0] and ticks > rows[-1][1]):
        rows.append(sample)
        state["rows"] = rows
        return True
    state["rows"] = [sample]
    state["previous"] = signature
    return False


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
    if "[CUDA] authentic guest POWERDOWN acknowledged" not in text:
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
    inspected = subprocess.run(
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
    result = subprocess.run(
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
           prefs: Path = NATIVE_PREFS) -> tuple[subprocess.Popen[str], run_newworld.OutputReader, Path]:
    command = [
        str(SLOT_BOOT), "--profile", profile, "--prefs", str(prefs),
        "--label", label, "--timeout", str(timeout), "--expect", expect,
    ]
    for key, value in env.items():
        command.extend(("--setenv", f"{key}={value}"))
    for overlay in (NATIVE.env if NATIVE else ()):
        command.extend(("--setenv", overlay))
    if NATIVE and NATIVE.trailing:
        # ss-slot-boot passes everything after `--` to the emulator and keeps the lock FD.
        command.extend(("--", *NATIVE.trailing))
    command = mark_test_boot(command)
    proc = subprocess.Popen(
        command, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, bufsize=1, pass_fds=NATIVE.pass_fds if NATIVE else (),
    )
    ACTIVE.append(proc)
    reader = run_newworld.OutputReader(proc)
    log = run_newworld.wait_for_launch(reader, proc, 45.0)
    if log is None:
        raise JourneyError(f"{label} did not publish an authoritative boot log")
    return proc, reader, log


def launch_product_target(target: Path, label: str, ui_dir: Path, *,
                          timeout: int = 300) -> tuple[subprocess.Popen[str],
                                                       run_newworld.OutputReader, Path]:
    """Boot the installed target exactly as `make e2e-installed-target` does (#2642).

    WHY: the installer profile does not apply the product VM policy, so a freshly
    installed 9.2.2 disk booted there lands in the #1897 failed-VM state ("not enough
    Virtual Memory ... Extensions have been disabled") and its timings mean nothing. Reusing
    run_installed_target_check's command keeps `sheep boot --system` and its policy in one
    place. Unlike that check this boots `target` itself, not a clone: the journey inspects
    the stopped disk afterwards. Headless (no --gui).
    """
    profile = product_target.selected_profile(target)
    if profile is None:
        raise JourneyError("`sheep boot --system` selected no profile for the installed target")
    command = product_target.product_boot_command(target, profile, label, timeout, ui_dir)
    for overlay in (NATIVE.env if NATIVE else ()):
        command += ["--env", overlay]
    if NATIVE and NATIVE.trailing:
        command += ["--", "--", *NATIVE.trailing]
    command = mark_test_boot(command)
    proc = subprocess.Popen(command, cwd=REPO, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, bufsize=1,
                            pass_fds=NATIVE.pass_fds if NATIVE else ())
    ACTIVE.append(proc)
    reader = run_newworld.OutputReader(proc)
    log = run_newworld.wait_for_launch(reader, proc, 900.0)  # includes host-lease queueing
    if log is None:
        raise JourneyError(f"{label} did not publish an authoritative boot log")
    return proc, reader, log


def assert_product_vm_policy(text: str, ui_dir: Path) -> None:
    """FAIL the journey on the failed-VM state, naming it (#1897), not a generic boot error.

    Established: the `[VM-STATE]` receipts agree with the published policy (#3451: the product
    default here is guest-controlled with VM started, hybrid with a decline elsewhere;
    sse2e/vm_policy.py), and the UIDUMP front window is not a modal alert (the failed-VM
    notice is one). Not established: a clean `$AF0` (the final
    shutdown block does that) or any workload.
    """
    reasons = product_target.vm_policy_failures(text)
    try:
        modal = uidump_modal_alert.detect_live(ui_dir, timeout=10.0)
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
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        if prefs.exists():
            for line in prefs.read_text(errors="replace").splitlines():
                if line.startswith("vncport "):
                    return int(line.split()[1])
        time.sleep(0.1)
    raise JourneyError("slot prefs did not publish a VNC port")


def unique_rpc_socket(text: str, what: str) -> Path:
    """The one C2.0 RPC endpoint this exact run's log announced (#29); see
    `run_siliconsheep_install.packaged_rpc_socket`. A missing or repeated announcement is UNMEASURED."""
    path = installer.packaged_rpc_socket(text)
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
        return installer.packaged_console(endpoint)
    return Vnc(port=endpoint)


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
        text, sysv = run_newworld.wait_for_text(
            boot_log, marker, SYSV_WAIT_TIMEOUT, proc, **options)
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
        port = pinned_listener(text) if boot_log_pin else vnc_port(boot_log)
        ready = run_newworld.wait_for_socket(port, 20.0)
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
         boot_log: Path | None = None) -> shutdown_wait.WaitResult:
    """SIGUSR1 the slot wrapper and wait for the guest's own Shut Down (#2502 progress wait).

    Without `boot_log` there is no in-band progress to read, so the wait is the fixed base
    bound exactly as before. A timeout raises StopTimeout (a JourneyError) carrying the wait
    record; its UNMEASURED verdict is honoured only by callers that check it.
    """
    tail = shutdown_wait.LogTail(boot_log) if boot_log is not None else None
    if proc.poll() is None:
        proc.send_signal(signal.SIGUSR1)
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

    def first(marker: str) -> int | None:
        for offset, line in enumerate(tail):
            if line.startswith(marker):
                return start + offset + 1
        return None

    markers = {
        "request": start + 1,
        "keyUp": first("[BOOT] Power key up"),
        "modalCandidate": first("[BOOT] modal candidate"),
        "actionReady": first("[BOOT] action control ready"),
        "confirmSent": first("[BOOT] confirming stable Shut Down"),
        "dialogCleared": first("[BOOT] dialog cleared"),
        "acknowledged": first("[CUDA] authentic guest POWERDOWN acknowledged"
                              if kind == "shutdown" else
                              "[CUDA] authentic guest RESET acknowledged"),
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
    ata_ring_lease: run_newworld.LifecycleLeaseIdentity | None = None,
    boot_log_pin: InstallerBootLogPin | None = None,
) -> Path:
    """Stop the installer and return the log qualified for copy-only postchecks."""
    global PENDING_INSTALLER_EVIDENCE
    requested_utc = datetime.now(timezone.utc).isoformat(timespec="seconds")
    shutdown_error = None
    shutdown_wait_record = None
    shutdown_capture = None
    try:
        if packaged:
            result = installer.stop_authentically(
                vm_home, proc, boot_log=boot_log, capture=True, owned_pid=installer_pid,
                read_boot_log=boot_log_pin.read_available if boot_log_pin else None)
        else:
            result = stop(proc, boot_log=boot_log)
        shutdown_wait_record = result.to_dict()
    except BaseException as exc:
        shutdown_error = exc
        if isinstance(exc, JourneyUnmeasured) or not isinstance(
                exc, (installer.siliconsheep.AcceptanceError, JourneyError)):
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
            run_evidence = retain_installer_run_evidence(
                artifacts, boot_log, proc,
                outcome=("installer-shutdown-passed" if shutdown_passed
                         else "installer-shutdown-failed"),
                stop_emulator=shutdown_capture is None and not shutdown_passed,
                error=shutdown_error, owned_pid=installer_pid,
                ata_access_ring_limit=ata_access_ring_limit, ata_ring_lease=ata_ring_lease,
                boot_log_pin=boot_log_pin)
            PENDING_INSTALLER_EVIDENCE = None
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
                power_sequence = classify_host_power_sequence(shutdown_log)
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
                                      "[CUDA] authentic guest POWERDOWN acknowledged" in shutdown_log),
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
            installer.retire_installer_exit_image(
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
        result = installer.stop_authentically(
            vm_home, proc, boot_log=boot_log, capture=True, **options)
        if result is not None:
            wait = result.to_dict()
        passed = True
    except installer.ShutdownTimeout as exc:
        # #2502: the wait already extended while the guest showed in-band progress; this is
        # its final verdict. UNMEASURED (load-confounded) is a distinct outcome, never a PASS.
        error = str(exc)
        wait, capture = exc.wait.to_dict(), exc.capture
        message = f"{boundary}: {exc}{power_signature_suffix(boot_log)}"
        if exc.wait.unmeasured:
            raise JourneyUnmeasured(message) from exc
        raise JourneyError(message) from exc
    except installer.siliconsheep.AcceptanceError as exc:
        error = str(exc)
        raise JourneyError(f"{boundary}: {exc}{power_signature_suffix(boot_log)}") from exc
    finally:
        text = boot_log.read_text(errors="replace") if boot_log.exists() else ""
        retained = artifacts / f"{boundary}-boot.log"
        retained.write_text(text)
        image_name = installer.target_exit_ram_image(boundary)
        if passed:
            # Same retention rule as the installer image (#2524): a passing boundary's memory
            # has no question attached, and the [EXIT-RAMDUMP] line stays in the receipt.
            ram_image = installer.retire_installer_exit_image(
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
    result = subprocess.run(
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
    result = subprocess.run(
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
    deadline = time.monotonic() + timeout
    previous = ""
    while time.monotonic() < deadline and proc.poll() is None:
        result = subprocess.run(
            [str(SHEEPSHAVER / "tools" / "apm-tool"), "info", str(target)],
            cwd=REPO, text=True, capture_output=True,
        )
        layout = result.stdout if result.returncode == 0 else ""
        complete = "Apple_HFS" in layout and " vol='" in layout and " blessed=" in layout
        if complete and layout == previous:
            return layout
        previous = layout if complete else ""
        time.sleep(1.0)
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
    for proc in ACTIVE:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                proc.kill()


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
        rpc_console=packaged)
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
                             if item.type == "control" and item.live_state == "live" and
                             item.actionable is True and item.value == 1 and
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
            target_proc, _target_reader, target_log = launch_product_target(
                target, "e2e-native-atapi-target-boot", target_ui)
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
    if packaged:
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
        if first_target_final.count("[CUDA] authentic guest RESET acknowledged") < 1:
            raise JourneyError("target boot lacks authentic RESET acknowledgement")
        if restart_final.count("[CUDA] authentic guest POWERDOWN acknowledged") < 1:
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
        if "[CUDA] authentic guest POWERDOWN acknowledged" not in mutated_final:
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
        if "[CUDA] authentic guest POWERDOWN acknowledged" not in restored_final:
            raise JourneyError("restored state A boot lacks authentic POWERDOWN acknowledgement")
        assert_iso_free_atapi(restored_final, "restored state A boot", require_summary=True)
        stopped_proc, stopped_log = restored_proc, restored_log
    else:
        relaunched_log = None
        mutated_log = None
        restored_log = None
        stop(target_proc, boot_log=target_log)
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
