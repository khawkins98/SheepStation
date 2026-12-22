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


HERE = Path(__file__).resolve().parents[1]
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
HOST_LEASE = SHEEPSHAVER / "tools" / "ns-host-lease"
SLOT_BOOT = SHEEPSHAVER / "tools" / "ss-slot-boot.sh"
NATIVE_PREFS = SHEEPSHAVER / "tools" / "prefs-templates" / "newworld-native-atapi-922.prefs"
INSTALLER_ROMS = {
    "v02.27": (None, NATIVE_PREFS),
    "v02.28": ("newworld-native-atapi-922-v0228",
               SHEEPSHAVER / "tools" / "prefs-templates" / "newworld-native-atapi-922-v0228.prefs"),
}
ACTIVE: list[subprocess.Popen[str]] = []
NATIVE: native_nvram.LaunchInputs | None = None
LAST_ARTIFACTS: Path | None = None
PENDING_INSTALLER_EVIDENCE: dict[str, object] | None = None
LAST_COPY_VERDICT: dict[str, object] | None = None
INSTALLER_PATCH_CONTEXT: dict[str, object] | None = None
LAST_PATCH_RECEIPT: dict[str, object] | None = None
PENDING_LIFECYCLE: Any = None

INSTALLER_BOOT_TIMEOUT = int(os.environ.get("NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT", "1200"))
SYSV_WAIT_TIMEOUT = float(os.environ.get("NS_E2E_NATIVE_ATAPI_SYSV_TIMEOUT", "150.0"))
SNAPSHOT_TIMEOUT = float(os.environ.get("NS_E2E_NATIVE_ATAPI_SNAPSHOT_TIMEOUT", "5.0"))
INSTALLER_COPY_DEADLINE_ERROR = "Mac OS installer did not complete within the timeout"

_INSTALL_OWNER: Any = None


def register_install_owner(mod: Any) -> None:
    """Bind the active run_native_atapi_install module so test monkeypatches apply."""
    global _INSTALL_OWNER
    if mod.__name__ == "run_native_atapi_install" or _INSTALL_OWNER is None:
        _INSTALL_OWNER = mod


def _n() -> Any:
    return _INSTALL_OWNER if _INSTALL_OWNER is not None else sys.modules[__name__]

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
        measured = {"collectedBeforePhaseEntryMonotonic": _n().time.monotonic(),
                    "collectedBeforePhaseEntryEpoch": _n().time.time()}
        golden = _n().run_golden_path
        listing = _n().subprocess.run(["ps", "-p", str(emulator_pid), "-o", "args="],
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
            "startedEpoch": _n().time.time(),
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
            observed = _n().time.monotonic() if event is None else event["monotonic"]
            if (isinstance(observed, bool) or not isinstance(observed, (float, int))
                    or not math.isfinite(observed) or observed < 0):
                raise ValueError("invalid host monotonic observation")
            if generation is None:
                try:
                    if self.owner is not None:
                        pid = self.owner.pid_for_log(boot_log) if boot_log else None
                    else:
                        pid = _n().installer.managed_emulator_pid(vm_home) if vm_home else None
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
                                  ata_ring_lease: Any = None,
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
    capture = _n().installer.capture_on_timeout if capture is None else capture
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
            verdict = _n().install_stall.classify(
                _n().install_stall.collect(artifacts, text or None, str(copy_outcome)))
            record["copyStageVerdict"] = verdict
            _n().LAST_COPY_VERDICT = verdict
            print(_n().install_stall.summary(verdict), file=sys.stderr)
            for line in _n().install_stall.explanation(verdict):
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
    if _n().INSTALLER_PATCH_CONTEXT is not None:
        # #3245 review: judge the installer patch receipt on every outcome. Recorded here for a
        # failing install too; only _main's PASS points act on it (installer_patch_failure).
        # A fault yields no verdict, which those PASS points treat as a failure to measure.
        _n().LAST_PATCH_RECEIPT = None
        try:
            try:
                launch_text = (artifacts / "installer-launch").read_text(errors="replace")
            except OSError:
                launch_text = None
            receipt = _n().install_patch_receipt.judge(text or None, _n().install_patch_receipt.build_context(
                guest_release=_n().INSTALLER_PATCH_CONTEXT.get("guestRelease"),
                copy_stage_outcome=copy_outcome, launch_text=launch_text,
                environ=os.environ, packaged=bool(_n().INSTALLER_PATCH_CONTEXT.get("packaged")),
                runner="run_native_atapi_install"))
            record["installerPatchReceipt"] = receipt
            _n().LAST_PATCH_RECEIPT = receipt
            print(_n().install_patch_receipt.summary(receipt), file=sys.stderr)
        except Exception as exc:
            record["installerPatchReceipt"] = {"verdict": None, "error": str(exc)}
            print(f"installer patch receipt unavailable: {exc}", file=sys.stderr)
    try:
        _n().run_newworld.write_json_artifact(artifacts / INSTALLER_RUN_EVIDENCE, record)
    except OSError as exc:
        print(f"installer run evidence unavailable: {exc}", file=sys.stderr)
    return record


def bind_installer_ata_ring(
    proc: subprocess.Popen[str], invocation_start: int, expected_binary: Path,
) -> Any:
    lease_args = dict(invocation_start=invocation_start, expected_binary=expected_binary,
                      expected_label="siliconsheep")
    try:
        identity = _n().run_newworld.wait_for_lifecycle_lease(
            proc, timeout=_n().installer.PACKAGED_BOOT_LOG_TIMEOUT_SECONDS, **lease_args)
    except (OSError, _n().run_newworld.LifecycleLeaseError) as exc:
        # Discovery has no bound run. Keep the nonce-bearing refusal contract
        # that the golden driver uses to associate this refusal with its attempt.
        raise JourneyUnmeasured(f"installer ATA access-ring launch identity: {exc}") from exc
    return _n().run_newworld.LifecycleLeaseGuard(identity, invocation_pid=proc.pid, **lease_args)


def remember_installer_launch(
    artifacts: Path, boot_log: Path, proc: subprocess.Popen[str], *,
    owned_pid=None, ata_access_ring_limit: int | None = None,
    ata_ring_guard: Any = None,
    reader: Any = None,
):
    """Register partial custody before checking the explicit arm's required log."""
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
            except _n().run_newworld.LifecycleLeaseError as exc:
                boot_log_pin.identity = None
                owner = _n().run_newworld.RelayExitEvidence(proc, reader, ata_ring_guard) if reader else None
                raise InstallerLeaseRefusal(exc, owner) from exc
            except OSError as exc:
                boot_log_pin.identity = None
                raise JourneyUnmeasured(f"installer ATA access-ring launch identity: {exc}") from exc
            return ata_ring_guard.identity.emulator_pid

    _n().PENDING_INSTALLER_EVIDENCE = {"artifacts": artifacts, "boot_log": boot_log, "proc": proc,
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
    if _n().INSTALLER_PATCH_CONTEXT is None:
        return None
    if _n().LAST_PATCH_RECEIPT is None:
        if os.environ.get(_n().install_patch_receipt.OPT_OUT_ENV) == "0":
            return None
        return ("installer patch receipt was not judged (see stderr); "
                f"see {_n().install_patch_receipt.ISSUE}")
    return _n().install_patch_receipt.failure(_n().LAST_PATCH_RECEIPT)


def retain_pending_installer_evidence(error: BaseException | None = None,
                                      returned: int | None = None) -> dict[str, object] | None:
    """Retain the installer rundir if no in-journey path did; called before cleanup (#2524).

    Runs on every exit from _main: an exception anywhere after the installer launched
    (copy-error dialog, copy timeout, harness error) or a return that never reached the
    installer shutdown boundary. Clears the pending record first so it runs at most once.
    """
    pending, _n().PENDING_INSTALLER_EVIDENCE = _n().PENDING_INSTALLER_EVIDENCE, None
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
    timeout = float(_n().installer.INSTALLER_COPY_TIMEOUT)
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
        timing = _n().installer.drive_installer(
            vnc, dump_dir, proc, artifacts, timeout=timeout,
            emulator_pid=emulator_pid, boot_log=boot_log,
            source_volume_title=source_volume_title,
            deadline_observer=record_deadline, phase_observer=retain_timeline,
            **log_options,
        )
    except _n().installer.siliconsheep.AcceptanceError as exc:
        observed = _n().time.monotonic()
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
                         "epoch": _n().time.time(), "outcome": outcome,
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
            retain_timeline({"event": "terminal-host-error", "monotonic": _n().time.monotonic(),
                             "epoch": _n().time.time(), "error": str(exc),
                             "guestProcessExitCode": proc.poll(),
                             "deadlineMonotonic": deadline_clock.get("deadline")})
        except Exception:
            pass
        raise

    observed = _n().time.monotonic()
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
                     "epoch": _n().time.time(), "outcome": "completed",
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

    def __init__(self, exc: Any,
                 owner: Any):
        self.record = _n().session.classify_lease_refusal(owner, exc)
        reason = self.record["reason"]
        if self.record["verdict"] == "FAIL":
            reason = f"{reason} ({_n().session.format_slot_outcome(self.record['slot_outcome'])})"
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
    _n().run_newworld.write_json_artifact(Path(path), {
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
    _n().subprocess.run(["cp", "-c", str(source), str(destination)], check=True)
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
    front_ptr = _n().vm_gate.window_ptr(snapshot, front)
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
            snapshot = _n().uidump.Snapshot(json.loads(raw_bytes))
        except (json.JSONDecodeError, KeyError, TypeError) as exc:
            raise JourneyError(f"invalid held-Disagree bound UIDUMP: {exc}") from exc
        crops = held_frame_crops(Path(frame["png"]))
        actual_parent = _n().vm_gate.window_ptr(snapshot, snapshot.front_window())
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


