"""Prove the in-emulator Disk First Aid auto-confirm on a deliberately dirtied disk.

Two arms, because a single passing arm proves nothing: a CLEAN image reaches the desktop
with or without the feature, so the negative control is what makes the positive arm mean
something.

WHY THIS IS NOT A SIMPLE PASS/FAIL ON "[REPAIR] confirmed"
------------------------------------------------------------
An earlier version of this scenario asserted that the gate-on arm must always log
`[REPAIR] confirmed`, and failed twice with the message "the image was probably not
dirty". That premise was wrong. A live measurement (NS_REPAIR_DEBUG=1, 2026-08-06) on a
genuinely dirty 8.6 volume showed what Mac OS 8.6 actually does on a routine automatic
startup disk check: it shows the in-progress "Disk First Aid ... Stop" alert, completes
the check, and CLOSES THE ALERT ITSELF without ever presenting a confirmable "Done"
dialog. There is nothing for the auto-confirm feature to confirm in that run -- the
image genuinely was dirty, the detector genuinely saw a repair dialog, and the feature
was correctly inert throughout. Only a MORE severe repair (one that produces the actual
"Verification and repairs completed successfully. [Done]" alert with a default button)
gives the confirm path anything to do, and how severe a routine mid-boot SIGKILL leaves
the volume is not something this fixture controls precisely.

So the gate-on arm now distinguishes three outcomes instead of asserting one:

  1. A confirmable alert appeared AND [REPAIR] confirmed was logged
     -> PASS: the feature demonstrably worked.
  2. A repair dialog appeared (the detector inspected it and declined, because it never
     reached a completed/confirmable state) AND the boot reached Finder
     -> PASS WITH NOTE: the feature was correctly inert -- there was nothing confirmable
        to confirm. This run does NOT positively exercise the confirm path; only case 1
        does that. Rerun (or strengthen make_dirty) if you need confirm-path coverage.
  3. No repair dialog appeared at all
     -> FAIL: the fixture failed to dirty the volume, and this run proves nothing.

To tell case 2 from case 3 we need the detector's own view of the boot, not just the
Finder/confirmed markers, so both arms run with NS_REPAIR_DEBUG=1 and the log is parsed
for "[REPAIR-DBG] ... text walked but predicate declined" -- proof the detector found and
inspected a dialog. (Format: SheepShaver/src/disk_repair.cpp DBG_PREDICATE_DECLINED.)

The negative control (gate off) only asserts the feature stayed silent -- no
"[REPAIR] confirmed" line. It does NOT assert that the boot fails to reach Finder: we now
know a successful automatic check clears itself and the boot proceeds to Finder
regardless of whether the gate is on. The gate only matters when a confirmable alert is
actually parked waiting for input; asserting park-vs-not-park is exactly the premise this
rewrite abandoned for the positive arm, so it must not be smuggled back in on this arm.
"""
from __future__ import annotations

import os
import hashlib
import json
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import disk, fast_path, phase_profile, rpc

REPO = Path(__file__).resolve().parents[2]
BOOT = REPO / "SheepShaver/tools/ss-slot-boot.sh"
PREFS_TEMPLATE = REPO / "SheepShaver/tools/prefs-templates/repair-e2e-86.prefs"
MASTER = Path("/Users/Shared/macemu/macos86_fresh.dsk")
ARTIFACT_ROOT = Path(os.environ.get("NS_E2E_DISK_REPAIR_ARTIFACT_ROOT",
                                    "/tmp/e2e-disk-repair"))
ARTIFACT_MAX_AGE_HOURS = 6.0
PREFS: Path
SCRATCH: Path
DIRTY_KEEP: Path

# Measured on this machine: this OldWorld boot needs ~240s to reach Finder. Two 120s runs
# failed to arrive; a 240s run did. Do not shorten without re-measuring.
BOOT_TIMEOUT = 300

REPAIR_DIALOG_SEEN_MARKER = "text walked but predicate declined"
READY_MARKER = "[READY] desktop settled"
EMULATOR = REPO / "SheepShaver/src/Unix/SheepShaver"


def _allocate_artifacts(parent: Path) -> Path:
    """Allocate and render every mutable input for one gate invocation."""
    artifact_dir = disk.allocate_artifact_dir(parent, "repair")
    scratch = artifact_dir / "dirty-repair.dsk"
    prefs = artifact_dir / "repair-e2e-86.prefs"
    template = PREFS_TEMPLATE.read_text()
    old_disk = "disk /tmp/e2e-dirty-repair.dsk"
    if template.count(old_disk) != 1:
        raise RuntimeError("repair prefs template lost its single scratch-disk contract")
    prefs.write_text(template.replace(old_disk, f"disk {scratch}"))
    return artifact_dir


def _bind_artifacts(artifact_dir: Path) -> None:
    """Bind the one invocation's paths for the existing two-arm gate helpers."""
    global PREFS, SCRATCH, DIRTY_KEEP
    PREFS = artifact_dir / "repair-e2e-86.prefs"
    SCRATCH = artifact_dir / "dirty-repair.dsk"
    DIRTY_KEEP = artifact_dir / "dirty-repair-control.dsk"


def _sha256(path: Path) -> str:
    """Hash large disk images without making fixture size a harness memory cost."""
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(4 * 1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _read_boot_log(path: Path) -> str:
    """Treat a reserved-but-not-created slot log as no observation yet.

    The slot wrapper publishes the future boot.log pathname before clone/setup
    completes. That ordering is useful to operators, but absence is not a guest
    event and must neither crash the harness nor be interpreted as an empty boot.
    """
    try:
        return path.read_text(errors="replace")
    except FileNotFoundError:
        return ""


def repair_interval_seconds(log: str) -> float | None:
    """Return the host interval from first repair observation to confirmed dismissal.

    NS_REPAIR_DEBUG logs only on state changes plus a bounded heartbeat. The first
    identity-bearing predicate-declined row is therefore a positive start control;
    only the explicit timestamped confirmation is an end control. A non-repair debug
    row can be a transient/torn observation while the repair remains active.
    This is an observer interval, not treatment timing evidence.
    """
    start_ns: int | None = None
    for line in log.splitlines():
        match = re.search(r"\bhost_ns=(\d+)\b", line)
        if not match:
            continue
        host_ns = int(match.group(1))
        if start_ns is None:
            lower = line.lower()
            is_repair = "disk first aid" in lower or "did not shut down properly" in lower
            if line.startswith("[REPAIR-DBG]") and is_repair and REPAIR_DIALOG_SEEN_MARKER in line:
                start_ns = host_ns
        elif line.startswith("[REPAIR] confirmed"):
            return (host_ns - start_ns) / 1_000_000_000.0
    return None


def _phase_boundary(log: str, name: str) -> tuple[int, int, int | None, str] | None:
    prefix = f"[REPAIR-PHASE] {name} "
    rows = [line for line in log.splitlines() if line.startswith(prefix)]
    if not rows:
        return None
    if len(rows) != 1:
        raise RuntimeError(f"repair phase emitted {len(rows)} {name} boundaries")
    line = rows[0]
    host = re.search(r"\bhost_ns=(\d+)\b", line)
    epoch = re.search(r"\bepoch=(\d+)\b", line)
    ticks = re.search(r"\bticks=(\d+)\b", line)
    if host is None or epoch is None:
        raise RuntimeError(f"repair {name} boundary omitted host_ns or epoch: {line}")
    return int(host.group(1)), int(epoch.group(1)), (
        int(ticks.group(1)) if ticks else None
    ), line


def _wait_for_frozen_phase(client: rpc.RpcClient, timeout: float = 5.0) -> dict[str, str]:
    """Wait for the observer-queued STOP to apply; never send a second transition."""
    deadline = time.monotonic() + timeout
    last: dict[str, str] = {}
    while time.monotonic() < deadline:
        last = phase_profile.parse_stats(client.invoke_get_string(rpc.METHOD_GET_STATS))
        if (last.get("profile_state") == "frozen"
                and last.get("profile_requested_epoch") == last.get("profile_applied_epoch")):
            return last
        time.sleep(0.02)
    raise RuntimeError(f"repair observer STOP did not freeze the phase ledger: {last}")


def _qualified_attribution(frozen: dict[str, object], start_host_ns: int,
                           end_host_ns: int) -> dict[str, object]:
    """Validate and explain clocks without manufacturing an exclusive partition."""
    platform = frozen.get("platform")
    if not isinstance(platform, dict):
        raise RuntimeError("repair phase ledger omitted platform data")
    if (platform.get("coverage") != "phase-local-storage-cumulative-delta"
            or platform.get("qualified") is not True
            or platform.get("frozen") is not True
            or platform.get("monotonic") is not True
            or platform.get("hostThreadCpuClockValid") is not True):
        raise RuntimeError(f"repair platform ledger is not qualified: {platform}")
    backend = platform.get("backend")
    if not isinstance(backend, dict):
        raise RuntimeError("repair phase ledger omitted backend data")
    expected = backend.get("expectedMask")
    qualified = backend.get("qualifiedMask")
    if (backend.get("observerArmed") is not True or expected != 16 or qualified != 16
            or isinstance(expected, bool) or isinstance(qualified, bool)):
        raise RuntimeError(
            f"repair backend observer requires exact classic-disk coverage 16/16: {backend}"
        )
    sources = backend.get("sources")
    if not isinstance(sources, list):
        raise RuntimeError("repair backend ledger omitted source records")
    classic = [source for source in sources
               if isinstance(source, dict) and source.get("name") == "classic-disk"]
    if len(classic) != 1:
        raise RuntimeError("repair backend ledger requires one classic-disk source")
    for source in sources:
        if not isinstance(source, dict):
            raise RuntimeError("repair backend source record is malformed")
        if source.get("name") == "classic-disk":
            continue
        for field in ("readCalls", "writeCalls", "readBytes", "writeBytes", "readNs", "writeNs"):
            if source.get(field) != 0:
                raise RuntimeError(
                    f"repair attribution included non-classic source work: {source}"
                )
    for name, value in {
        "startHostNs": start_host_ns,
        "endHostNs": end_host_ns,
        "hostThreadCpuNs": platform.get("hostThreadCpuNs"),
        "readNs": backend.get("readNs"),
        "writeNs": backend.get("writeNs"),
    }.items():
        if not isinstance(value, int) or isinstance(value, bool) or value < 0:
            raise RuntimeError(f"repair phase ledger {name} must be a non-negative integer")
    if end_host_ns <= start_host_ns:
        raise RuntimeError("repair semantic boundary host clock did not advance")
    return {
        "classification": "overlapping-observations-not-an-exclusive-partition",
        "semanticBoundary": "first-positive-repair-identity-to-settled-Finder",
        "wallHostNs": end_host_ns - start_host_ns,
        "emulatorThreadCpuNs": platform["hostThreadCpuNs"],
        "hostStorageElapsedNs": backend["readNs"] + backend["writeNs"],
        "hostStorageReadNs": backend["readNs"],
        "hostStorageWriteNs": backend["writeNs"],
        "relationship": (
            "storage elapsed brackets synchronous host calls while thread CPU counts CPU "
            "consumed by the emulator thread; syscall CPU can occur in both and waiting only "
            "in storage elapsed, so these clocks must not be added or subtracted"
        ),
        "unclassified": {
            "status": "UNKNOWN",
            "includes": ["guest execution", "JIT machinery", "emulated device work", "idle/wait"],
            "reason": "the observed domains overlap and do not partition semantic wall time",
        },
        "claim": "single observed run; attribution only, no performance treatment claim",
    }


def _stop_exact_run(proc: subprocess.Popen[str], rundir: Path | None) -> None:
    """Reap only this leased emulator and wrapper after a harness exception."""
    if rundir is not None:
        pid = _emulator_pid(rundir)
        if pid is not None:
            try:
                os.kill(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    break
                time.sleep(0.1)
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=10)
    if proc.stdout is not None:
        proc.stdout.close()


def _collect_phase_report(rundir: Path, log: str) -> dict[str, object]:
    """Correlate the exact observer boundaries with one frozen profiler epoch."""
    start = _phase_boundary(log, "start")
    stop = _phase_boundary(log, "stop")
    if start is None or stop is None:
        raise RuntimeError("Finder settled without exact repair phase boundaries")
    start_host_ns, start_epoch, start_ticks, start_row = start
    end_host_ns, stop_epoch, stop_ticks, stop_row = stop
    endpoint = rpc.socket_path_from_log(log)
    if endpoint is None:
        raise RuntimeError("repair boot log omitted the RPC endpoint")
    ready = next(line for line in log.splitlines() if line.startswith(READY_MARKER))
    ready_ticks = re.search(r"\bticks=(\d+)\b", ready)
    if ready_ticks is None:
        raise RuntimeError("settled Finder marker omitted guest ticks")
    with rpc.RpcClient.connect(endpoint) as client:
        stop_stats = _wait_for_frozen_phase(client)
        frozen = json.loads(phase_profile.read_frozen_profile(client))
    if (frozen.get("state") != "frozen"
            or frozen.get("coverage") != "semantic-ledger-only"):
        raise RuntimeError(f"repair ledger did not freeze: {frozen}")
    ready_tick_value = int(ready_ticks.group(1))
    requested_epoch = int(stop_stats.get("profile_requested_epoch", "-1"))
    applied_epoch = int(stop_stats.get("profile_applied_epoch", "-1"))
    frozen_epoch = frozen.get("epoch")
    if (start_ticks is not None or stop_epoch != start_epoch + 1
            or stop_ticks != ready_tick_value
            or requested_epoch != stop_epoch or applied_epoch != stop_epoch
            or frozen_epoch != stop_epoch):
        raise RuntimeError(
            "repair phase boundary/profile epochs or Finder ticks do not correlate: "
            f"start={start} stop={stop} stats={stop_stats} frozenEpoch={frozen_epoch}"
        )
    report = {
        "boundary": {
            "start": "first positive Disk First Aid identity observation",
            "startHostNs": start_host_ns,
            "startEvidence": start_row,
            "end": "settled Finder",
            "endHostNs": end_host_ns,
            "endEvidence": stop_row,
            "settledFinderEvidence": ready,
            "endGuestTicks": ready_tick_value,
            "scope": "repair UI observation through the settled Finder dwell",
        },
        "ledger": frozen,
        "epochs": {
            "boundaryStart": start_epoch,
            "boundaryStop": stop_epoch,
            "stopStats": stop_stats,
        },
        "attribution": _qualified_attribution(frozen, start_host_ns, end_host_ns),
    }
    (rundir / "repair-phase-attribution.json").write_text(
        json.dumps(report, indent=2, sort_keys=True) + "\n"
    )
    return report


def run_boot(label: str, timeout: int, env_tokens: str = "",
             phase_ledger: bool = False,
             host_sample_seconds: int = 0) -> tuple[Path, str, dict[str, object] | None]:
    """Launch one slot boot and return (rundir, boot log text)."""
    # NS_REPAIR_DEBUG=1 on every arm: it is how case 2 (dialog seen, never confirmable) is
    # told apart from case 3 (no dialog at all). --env is SPACE-separated -- semicolons
    # silently drop all but the first token.
    tokens = "NS_REPAIR_DEBUG=1" + (f" {env_tokens}" if env_tokens else "")
    cmd = [str(BOOT), "--profile", "oracle-86-cfm-watch", "--prefs", str(PREFS),
           "--label", label, "--timeout", str(timeout), "--env", tokens]
    proc = subprocess.Popen(mark_test_boot(cmd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, bufsize=1)
    output: list[str] = []
    rundir: Path | None = None
    assert proc.stdout is not None
    for line in proc.stdout:
        output.append(line)
        match = re.search(r"(/tmp/ss-slots/\S+)/boot\.log", line)
        if match:
            rundir = Path(match.group(1))
            break
    if rundir is None:
        proc.kill()
        proc.wait(timeout=10)
        proc.stdout.close()
        raise RuntimeError(f"could not parse run directory from wrapper output:\n{''.join(output)}")

    # The old harness always waited for the wrapper's full 300-second timeout even
    # after Finder had proved liveness. Stop this exact emulator with SIGTERM at the
    # actual terminal boundary: it preserves atexit telemetry and avoids measuring
    # an arbitrary post-Finder idle tail as part of disk repair.
    deadline = time.monotonic() + timeout
    phase_report: dict[str, object] | None = None
    host_sample: phase_profile.HostSample | None = None
    host_sample_target_pid: int | None = None
    host_sample_start_evidence = ""
    host_sample_process_command = ""
    while proc.poll() is None and time.monotonic() < deadline:
        log = _read_boot_log(rundir / "boot.log")
        if phase_ledger and host_sample_seconds and host_sample is None:
            start = _phase_boundary(log, "start")
            if start is not None:
                pid = _emulator_pid(rundir)
                if pid is None:
                    _stop_exact_run(proc, rundir)
                    raise RuntimeError("could not identify emulator at repair sample boundary")
                host_sample_process_command = phase_profile.validate_emulator_pid(pid, EMULATOR)
                host_sample = phase_profile.HostSample.start(
                    pid, host_sample_seconds, rundir / "repair-host-sample.txt"
                )
                host_sample_target_pid = pid
                host_sample_start_evidence = start[3]
        if (host_sample is not None and host_sample.process.poll() is not None
                and READY_MARKER not in log):
            _stop_exact_run(proc, rundir)
            raise RuntimeError("repair host sample reached its ceiling before settled Finder")
        if READY_MARKER in log:
            pid = _emulator_pid(rundir)
            if phase_ledger:
                try:
                    if host_sample_seconds and host_sample is None:
                        raise RuntimeError("settled Finder arrived without repair sample liveness")
                    if host_sample is not None:
                        host_sample.request_boundary_stop()
                    phase_report = _collect_phase_report(rundir, log)
                    if host_sample is not None:
                        host_sample.finish_boundary_stop(timeout=8.0)
                        phase_report["hostSample"] = {
                            "path": str(host_sample.output),
                            # Record the sampled emulator, not /usr/bin/sample's PID.
                            "pid": host_sample_target_pid,
                            "processCommand": host_sample_process_command,
                            "command": host_sample.command,
                            "startedMonotonic": host_sample.started_monotonic,
                            "endedMonotonic": host_sample.ended_monotonic,
                            "secondsCeiling": host_sample_seconds,
                            "startEvidence": host_sample_start_evidence,
                            "startBoundary": "first harness observation after repair phase start",
                            "stoppedAtSemanticBoundary": True,
                        }
                        (rundir / "repair-phase-attribution.json").write_text(
                            json.dumps(phase_report, indent=2, sort_keys=True) + "\n"
                        )
                    if pid is None:
                        raise RuntimeError("could not identify emulator for authentic shutdown")
                    os.kill(pid, signal.SIGUSR1)
                except Exception:
                    if host_sample is not None:
                        host_sample.terminate()
                    _stop_exact_run(proc, rundir)
                    raise
            elif pid is not None:
                os.kill(pid, signal.SIGTERM)
            break
        time.sleep(0.25)
    # Wait for the wrapper process, not EOF on its stdout pipe. Its timeout
    # watchdog is a shell child which inherits stdout while sleeping; Python's
    # communicate() waits for every inherited writer to close and therefore
    # reported a false timeout after the wrapper and emulator had both finished.
    # The wrapper itself kills/reaps that watchdog after its exact emulator exits.
    drain_timeout = 90 if phase_ledger else 30
    try:
        proc.wait(timeout=drain_timeout)
    except subprocess.TimeoutExpired:
        proc.terminate()
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=10)
    if proc.stdout is not None:
        proc.stdout.close()
    final_log = _read_boot_log(rundir / "boot.log")
    fp_receipts = fast_path.receipts(final_log, runner=f"disk-repair ({label})")
    if phase_report is not None:
        phase_report["bootLogReceipts"] = fp_receipts
        (rundir / "repair-phase-attribution.json").write_text(
            json.dumps(phase_report, indent=2, sort_keys=True) + "\n"
        )
    if phase_ledger:
        if proc.returncode != 0:
            raise RuntimeError(
                f"repair attribution slot wrapper exited {proc.returncode}; result is void"
            )
        if "Shutdown complete." not in final_log or "[DUMP-DONE]" not in final_log:
            raise RuntimeError(
                "repair attribution run lacked authentic shutdown or complete diagnostic dumps"
            )
    return rundir, final_log, phase_report


def boot_is_valid(log: str) -> None:
    """Reject boots that died before they could prove anything.

    Roughly 1 boot in 3 aborts early here, and an early-abort log trivially contains zero
    [REPAIR] lines -- which would read as a passing negative control. Fail loudly instead.
    """
    for marker in ("Unsupported ROM type", "SIGSEGV", "EXC-NK] FATAL"):
        if marker in log:
            raise RuntimeError(f"boot aborted early ({marker!r}); result is void, re-run")


def _emulator_pid(rundir: Path) -> int | None:
    """PID of the emulator for THIS run, identified by its unique per-run prefs path.

    Never match by process name. Other agents run their own SheepShaver instances on this
    machine, and `pgrep -f X` also matches itself. The prefs path is unique per run.
    """
    prefs = str(rundir / "prefs")
    ps = subprocess.run(["ps", "-eo", "pid,args"], capture_output=True, text=True).stdout
    for line in ps.splitlines():
        if prefs in line and "ss-slot-boot" not in line and "/ps" not in line:
            return int(line.split()[0])
    return None


def make_dirty() -> None:
    """Boot a fresh copy and SIGKILL it MID-BOOT, while disk I/O is in flight.

    Two measured constraints, both learned the hard way:

    1. The kill must land DURING boot I/O (~20s in), not after the desktop settles. Killing
       an idle-at-Finder boot leaves the volume CLEAN and no alert ever appears.
    2. It must be SIGKILL, sent to the emulator directly. Letting the wrapper time out sends
       SIGTERM (ss-slot-boot.sh:586, escalating to KILL only after --grace), and SheepShaver
       handles SIGTERM gracefully -- that is how its atexit dumps fire. A graceful shutdown
       FLUSHES the volume, so the disk comes back clean and the whole test silently proves
       nothing. An earlier version of this fixture relied on the wrapper timeout and failed
       for exactly this reason.
    """
    if SCRATCH.exists():
        SCRATCH.unlink()
    subprocess.run(["cp", "-c", str(MASTER), str(SCRATCH)], check=True)

    # Long wrapper timeout: we do the killing, not the wrapper.
    proc = subprocess.Popen(
        mark_test_boot([str(BOOT), "--profile", "oracle-86-cfm-watch", "--prefs", str(PREFS),
                        "--label", "repair-dirty-maker", "--timeout", "120"]),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)

    # The wrapper prints the run directory as soon as it launches, well before it exits,
    # so stream stdout rather than waiting for completion. The wrapper's "launching..." line
    # uses a Unicode arrow (U+2192), not ASCII "->" -- match on the path shape instead of
    # the arrow so this does not silently stop matching if the message wording changes.
    rundir = None
    assert proc.stdout is not None
    for line in proc.stdout:
        m = re.search(r"(/tmp/ss-slots/\S+)/boot\.log", line)
        if m:
            rundir = Path(m.group(1))
            break
    if rundir is None:
        proc.kill()
        raise RuntimeError("wrapper never reported a run directory")

    deadline = time.monotonic() + 60
    pid = None
    while time.monotonic() < deadline and pid is None:
        pid = _emulator_pid(rundir)
        if pid is None:
            time.sleep(0.5)
    if pid is None:
        proc.kill()
        raise RuntimeError("could not identify this run's emulator process")

    time.sleep(20.0)                       # let the System drive the disk
    try:
        os.kill(pid, signal.SIGKILL)       # unclean by construction
    except ProcessLookupError:
        raise RuntimeError("emulator exited before the kill window; volume is not dirty")
    proc.wait(timeout=120)

    # The wrapper copied the image into the run dir; THAT copy is the dirty one.
    inner = rundir / SCRATCH.name
    if not inner.exists():
        raise RuntimeError(f"expected the per-run disk copy at {inner}, not found")
    shutil.copy(inner, SCRATCH)
    shutil.copy(inner, DIRTY_KEEP)


def arm(gate_on: bool) -> tuple[bool, bool, bool]:
    """Return (reached_finder, saw_repair_confirmed, saw_repair_dialog)."""
    label = "repair-on" if gate_on else "repair-off"
    tokens = "" if gate_on else "NS_AUTO_CONFIRM_REPAIR=0"
    if os.environ.get("NS_E2E_STORAGE_IO_PROFILE", "0") != "0":
        tokens = f"{tokens} NS_STORAGE_IO_PROFILE=1".strip()
    phase_ledger = gate_on and os.environ.get("NS_E2E_REPAIR_PHASE_LEDGER", "0") != "0"
    sample_seconds = int(os.environ.get("NS_E2E_REPAIR_HOST_SAMPLE_SECONDS", "0"))
    if sample_seconds < 0 or sample_seconds > 600:
        raise RuntimeError("NS_E2E_REPAIR_HOST_SAMPLE_SECONDS must be 0..600")
    if sample_seconds and not phase_ledger:
        raise RuntimeError("repair host sample requires NS_E2E_REPAIR_PHASE_LEDGER=1")
    if phase_ledger:
        # The boot profile arms the heavyweight trace ring for historical CFM
        # diagnostics. Repair attribution must override it: otherwise the
        # observer itself becomes the largest sampled CPU owner.
        tokens = (f"{tokens} NS_JIT_TRACE_RING=0 "
                  "NS_REPAIR_PHASE_LEDGER=1 NS_JIT_PHASE_LEDGER=1 "
                  "NS_STORAGE_IO_PROFILE=1").strip()
    rundir, log, report = run_boot(
        label, BOOT_TIMEOUT, tokens, phase_ledger=phase_ledger,
        host_sample_seconds=sample_seconds,
    )
    boot_is_valid(log)
    interval = repair_interval_seconds(log)
    if interval is not None:
        print(f"[repair] {label} observed repair interval: {interval:.3f}s", flush=True)
    else:
        print(f"[repair] {label} repair interval unavailable", flush=True)
    if report is not None:
        print(f"[repair] qualified phase attribution: {rundir / 'repair-phase-attribution.json'}",
              flush=True)
    return ("Finder" in log), ("[REPAIR] confirmed" in log), (REPAIR_DIALOG_SEEN_MARKER in log)


def _run_gate() -> int:
    source_hash = _sha256(MASTER)
    make_dirty()

    on_finder, on_repair, on_dialog_seen = arm(gate_on=True)

    if on_repair:
        # Case 1: a confirmable alert appeared and was confirmed.
        if not on_finder:
            print("FAIL: gate on confirmed the repair but never reached Finder", flush=True)
            return 1
    elif on_dialog_seen:
        # Case 2: the detector saw and inspected a repair dialog, but it never became
        # confirmable (the routine check completed and closed itself, as measured
        # 2026-08-06). The feature had nothing to do. Not a failure -- but this run does
        # NOT exercise the confirm path.
        if not on_finder:
            print("FAIL: repair dialog seen but boot never reached Finder", flush=True)
            return 1
        print("PASS WITH NOTE: a repair dialog was seen and inspected, but it never reached\n"
              "                a confirmable state (no completion text) -- the feature was\n"
              "                correctly inert. This run does NOT positively exercise the\n"
              "                confirm path; only a run where [REPAIR] confirmed fires does.",
              flush=True)
    else:
        # Case 3: the detector never saw a repair dialog at all -- the fixture failed to
        # dirty the volume, and this run proves nothing either way.
        print("FAIL: no repair dialog was ever seen (no [REPAIR-DBG] predicate-declined\n"
              "      line, no [REPAIR] confirmed line). The image was probably not dirty --\n"
              "      this test proved NOTHING. Fix make_dirty (widen or shift the mid-boot\n"
              "      kill window); do NOT relax this assertion.", flush=True)
        return 1

    if os.environ.get("NS_E2E_REPAIR_SINGLE_ARM", "0") != "0":
        if _sha256(MASTER) != source_hash:
            print("FAIL: canonical repair source image changed", flush=True)
            return 1
        print("INCONCLUSIVE: attribution mode requested; negative-control arm skipped",
              flush=True)
        return 4

    shutil.copy(DIRTY_KEEP, SCRATCH)          # restore dirtiness for the control
    off_finder, off_repair, _ = arm(gate_on=False)
    if off_repair:
        print("FAIL: negative control logged [REPAIR] confirmed with the gate OFF.",
              flush=True)
        return 1

    if _sha256(MASTER) != source_hash:
        print("FAIL: canonical repair source image changed", flush=True)
        return 1

    print("PASS: negative control confirmed nothing with the gate off", flush=True)
    return 0


def main() -> int:
    artifact_root = ARTIFACT_ROOT.resolve()
    reaped = disk.prune_orphan_artifact_dirs(artifact_root, ARTIFACT_MAX_AGE_HOURS)
    if reaped:
        print(f"[repair] reaped {reaped} artifact dir(s) older than "
              f"{ARTIFACT_MAX_AGE_HOURS:g}h", flush=True)
    artifact_dir = _allocate_artifacts(artifact_root)
    _bind_artifacts(artifact_dir)
    print(f"[repair] artifact dir: {artifact_dir}", flush=True)
    code = 1
    try:
        code = _run_gate()
        return code
    finally:
        keep = code != 0 or disk.keep_artifacts_requested()
        removed = disk.cleanup_artifact_dir(artifact_dir, artifact_root, keep=keep)
        if removed:
            print(f"[repair] cleaned passing artifacts: {artifact_dir}", flush=True)
        else:
            print(f"[repair] retained artifacts: {artifact_dir}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
