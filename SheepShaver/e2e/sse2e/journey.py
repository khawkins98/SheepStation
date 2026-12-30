"""Layer-4 composable typed Python journey runner and shared workload helpers (#3537).

Strictly obeys ``ARCHITECTURE.md`` §1, §6:
  - Imports only Layer 1–3 modules under ``sse2e/`` plus Python stdlib.
  - Zero ``run_*`` imports.
  - Plain typed Python journeys (``JourneyStep``, ``JourneySpec``,
    ``JourneyContext``, ``JourneyResult``, ``JourneyRunner``) — no custom
    YAML or DSL parser, and offline unit-testable with fake sessions/drivers.
  - Houses shared runner infrastructure (provenance, contention, profile,
    media build, state capture, and verdict/result helpers) so active 9.2.2
    runners can drop cross-runner ``run_*`` imports.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
import os
import shlex
from pathlib import Path
import subprocess
import tempfile
import time
from typing import Any, Callable

from . import (
    driver as driver_mod,
    failure_bundle,
    finder as finder_mod,
    guards,
    media_preflight,
    ocr,
    phase_profile,
    rpc,
    session as session_mod,
    shared_driver,
    uidump,
    waits,
)


DEFAULT_APPS = Path("/Users/Shared/macemu/e2e-apps.dsk")
# #70 stage 3: the refreshed copy (assets.toml `disk-boot-922-bench`). The original
# macos922-bench-ata.dsk carries the pre-#526 driver bdc8c141... and is refused below.
DEFAULT_BOOT_922 = Path("/Users/Shared/macemu/macos922-bench-ata-drv526.dsk")
ACTIVE_EMULATOR_CPU_PCT = 5.0
MAX_LOAD_PER_LOGICAL_CPU = 1.0
SUMMARY_METRICS = (
    "guest_insns_per_s",
    "generated_entries_per_s",
    "dispatch_per_s",
    "chained_per_s",
    "inline_fallbacks_per_s",
    "interpreter_blocks_per_s",
    "launch_s",
    "quit_s",
)


@dataclass(frozen=True)
class Workload:
    """Declarative specification for one NewWorld 9.2.2 application workload."""

    name: str
    folders: tuple[str, ...]
    app: str
    app_signal: str
    activity: tuple[tuple[float, str], ...]
    settle_seconds: float = 4.0


# ---------------------------------------------------------------------------
# Shared workload provenance, media, profile, contention, and capture helpers
# ---------------------------------------------------------------------------


def ab_schedule(runs_per_arm: int) -> tuple[str, ...]:
    """Counterbalance order while preserving the proven three-run ABBAAB shape."""
    if runs_per_arm < 1:
        raise ValueError("runs per arm must be at least one")
    schedule: list[str] = []
    for pair in range(runs_per_arm):
        schedule.extend(("A", "B") if pair % 2 == 0 else ("B", "A"))
    return tuple(schedule)


def workload_identity(
    workload: Workload,
    boot_sha: str,
    apps_sha: str,
    *,
    profile: str = "newworld-e2e-v0228",
) -> tuple[str, dict[str, Any]]:
    """Return the deterministic SHA-256 identity and manifest for ``workload``."""
    manifest: dict[str, Any] = {
        "schema_version": 1,
        "name": workload.name,
        "profile": profile,
        "guest_system": "9.2.2",
        "folders": list(workload.folders),
        "app": workload.app,
        "activity": [list(item) for item in workload.activity],
        "boot_sha256": boot_sha,
        "apps_sha256": apps_sha,
    }
    encoded = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(encoded).hexdigest(), manifest


def profile_summary(profile: dict[str, Any]) -> dict[str, object]:
    """Turn frozen JIT phase-profile counters into per-second throughput metrics."""
    elapsed = float(profile.get("elapsedSeconds") or 0.0)
    if elapsed <= 0.0:
        raise RuntimeError("frozen profile omitted a positive elapsed interval")
    cpu = profile.get("cpu") or {}

    def rate(value: object) -> float:
        return float(value or 0) / elapsed

    return {
        "elapsed_s": elapsed,
        "generated_entries": int(profile.get("total") or 0),
        "guest_insns": int(profile.get("guestInsns") or 0),
        "dispatch_total": int(profile.get("dispatchTotal") or 0),
        "chained_total": int(profile.get("chainedTotal") or 0),
        "unique_blocks": int(profile.get("uniqueBlocks") or 0),
        "inline_fallback_total": int(cpu.get("inlineFallbackTotal") or 0),
        "interpreter_block_total": int(cpu.get("interpreterBlockTotal") or 0),
        "jit_to_interpreter": int(cpu.get("jitToInterpreter") or 0),
        "interpreter_to_jit": int(cpu.get("interpreterToJit") or 0),
        "generation_stable": bool(profile.get("generationStable")),
        "cpu_qualified": bool(cpu.get("qualified")),
        "invalidation": cpu.get("invalidation") or {},
        "guest_insns_per_s": rate(profile.get("guestInsns")),
        "generated_entries_per_s": rate(profile.get("total")),
        "dispatch_per_s": rate(profile.get("dispatchTotal")),
        "chained_per_s": rate(profile.get("chainedTotal")),
        "inline_fallbacks_per_s": rate(cpu.get("inlineFallbackTotal")),
        "interpreter_blocks_per_s": rate(cpu.get("interpreterBlockTotal")),
    }


def build_workload_media(
    output: Path,
    apps: Path,
    *,
    boot_disk: Path | None = None,
    apm_tool: Path | None = None,
    cwd: Path | None = None,
) -> Path:
    """Derive a disposable NewWorld 9.2.2 ATA disk with ``apps`` grafted and Desktop Folder seeded."""
    boot = (
        boot_disk
        if boot_disk is not None
        else Path(os.environ.get("NS_E2E_NEWWORLD_BOOT", str(DEFAULT_BOOT_922)))
    ).resolve()
    if not boot.is_file():
        hint = ""
        legacy = boot.with_name("macos922-bench-ata.dsk")
        if boot.name == DEFAULT_BOOT_922.name and legacy.is_file():
            # #70 stage 3: a host with only the pre-migration file needs the copy-only refresh.
            hint = (f" (asset disk-boot-922-bench; make it from the stale original with "
                    f"`sheep media refresh-driver {shlex.quote(str(legacy))} "
                    f"-o {shlex.quote(str(boot))}`, or set "
                    f"NS_E2E_NEWWORLD_BOOT)")
        raise RuntimeError(f"NewWorld 9.2.2 boot disk is absent: {boot}{hint}")
    # The graft below copies the source's driver verbatim, so a stale one would reach the guest.
    media_preflight.check_ata_driver(boot, role="NewWorld 9.2.2 boot disk source")
    tool = apm_tool if apm_tool is not None else session_mod.APM_TOOL
    work_cwd = cwd if cwd is not None else session_mod.SHEEPSHAVER.parent
    run = subprocess.run(
        [
            str(tool),
            "graft",
            "--disk",
            str(boot),
            "--hfs",
            str(apps),
            "--out",
            str(output),
            "--name",
            "E2E Apps",
            "--reuse-free",
        ],
        cwd=work_cwd,
        capture_output=True,
        text=True,
    )
    if run.returncode != 0:
        raise RuntimeError(
            f"failed to derive NewWorld workload media: {(run.stderr or run.stdout).strip()}"
        )
    # Keep both the benchmark master and the derived startup partition locked.
    # The stripped 9.2.2 image lacks a Desktop Folder, which Finder cannot
    # create on locked media. Seed just that directory into the disposable
    # output host-side; hfsutils' ordinal 1 is APM p6, the startup HFS.
    hfs_home = Path(tempfile.mkdtemp(prefix="ns-workload-hfs-"))
    hfs_env = {**os.environ, "HOME": str(hfs_home)}
    mounted = False
    try:
        run = subprocess.run(
            ["hmount", str(output), "1"],
            env=hfs_env,
            capture_output=True,
            text=True,
        )
        if run.returncode != 0:
            raise RuntimeError(
                f"failed to mount disposable startup HFS: {(run.stderr or run.stdout).strip()}"
            )
        mounted = True
        run = subprocess.run(
            ["hmkdir", ":Desktop Folder"],
            env=hfs_env,
            capture_output=True,
            text=True,
        )
        if run.returncode != 0 and "exists" not in (run.stderr or run.stdout).lower():
            raise RuntimeError(
                f"failed to seed disposable Desktop Folder: {(run.stderr or run.stdout).strip()}"
            )
    finally:
        if mounted:
            subprocess.run(["humount"], env=hfs_env, capture_output=True, text=True)
        import shutil

        shutil.rmtree(hfs_home, ignore_errors=True)
    return boot


def validate_provenance(
    runner: Any,
    *,
    expected_binary_env: str = "NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256",
    expected_revision_env: str = "NS_E2E_WORKLOAD_EXPECTED_GIT_REVISION",
) -> tuple[Path, dict[str, str], dict[str, str]]:
    """Validate slot launch provenance and optional batch binary/revision locks."""
    slot_owner = getattr(runner, "_runner", runner) if getattr(runner, "run_dir", None) is None else runner
    if getattr(slot_owner, "run_dir", None) is None:
        raise RuntimeError("slot run omitted its launch provenance directory")
    launch = slot_owner.launch_metadata()
    binary, metadata = session_mod.validate_launch_provenance(launch)
    expected_binary = os.environ.get(expected_binary_env, "")
    expected_revision = os.environ.get(expected_revision_env, "")
    if bool(expected_binary) != bool(expected_revision):
        raise RuntimeError("partial workload batch provenance is not allowed")
    if expected_binary and metadata["binary_sha256"] != expected_binary:
        raise RuntimeError("workload child launched a different emulator binary")
    if expected_revision and metadata["git_revision"] != expected_revision:
        raise RuntimeError("repository revision changed during the workload batch")
    return binary, metadata, launch


def validated_asset_sha(path: Path, expected_env: str = "") -> str:
    """Compute ``path`` SHA-256 and enforce ``expected_env`` if set."""
    actual = session_mod.file_sha256(path)
    expected = os.environ.get(expected_env, "") if expected_env else ""
    if expected and actual != expected:
        raise RuntimeError(f"private workload asset changed: {path}")
    return actual


def capture_state(
    vnc: Any,
    dump_dir: Path | None,
    artifacts: Path,
    stem: str,
    runner: Any = None,
    *,
    driver: Any = None,
    snapshot_timeout: float = 10.0,
) -> uidump.Snapshot | None:
    """Capture screenshot + UIDUMP text/JSON to ``artifacts/stem.*``, propagating lease errors."""
    artifacts = Path(artifacts)
    try:
        if vnc is not None:
            vnc.capture(str(artifacts / f"{stem}.png"))
        elif driver is not None and callable(getattr(driver, "capture_screen", None)):
            driver.capture_screen(artifacts / f"{stem}.png")
    except session_mod.LifecycleLeaseError:
        raise
    except Exception as exc:
        (artifacts / f"{stem}-capture-error.txt").write_text(
            f"VNC capture unavailable: {exc}\n"
        )
    try:
        # A driver owns its session's transport and lease checks even when it
        # has no explicit transport and the legacy dump directory is present.
        if driver is not None:
            snap = driver.snapshot(timeout=snapshot_timeout, enforce_guards=False)
        elif runner is not None and callable(getattr(runner, "action", None)) and dump_dir is not None:
            snap = runner.action(lambda: uidump.snapshot(dump_dir, timeout=snapshot_timeout))
        elif dump_dir is not None:
            snap = uidump.snapshot(dump_dir, timeout=snapshot_timeout)
        else:
            raise RuntimeError("capture_state requires dump_dir or driver")
        (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
        (artifacts / f"{stem}.json").write_text(
            json.dumps(snap.raw, indent=2, sort_keys=True) + "\n"
        )
        print(snap.render(), flush=True)
        return snap
    except session_mod.LifecycleLeaseError:
        raise
    except Exception as exc:
        (artifacts / f"{stem}.txt").write_text(f"UIDUMP unavailable: {exc}\n")
        return None


def start_profile(
    runner: Any,
    on_wait: Callable[..., Any] | None = None,
) -> tuple[Any, dict[str, str]]:
    """Attach lease-guarded C2.0 RPC client and start the JIT phase profiler."""
    slot_owner = (
        runner
        if callable(getattr(runner, "guarded_client", None))
        else getattr(runner, "runner", runner)
    )
    endpoint = rpc.socket_path_from_log(slot_owner.log_text())
    if endpoint is None:
        raise RuntimeError("boot log omitted the RPC endpoint")
    client = slot_owner.guarded_client(
        slot_owner.action(lambda: rpc.RpcClient.connect(endpoint))
    )
    return client, phase_profile.request_and_wait(
        client, phase_profile.PROFILE_START, "active", on_wait=on_wait
    )


def parse_active_emulators(
    output: str,
    exclude_pids: set[int] | frozenset[int] = frozenset(),
) -> list[dict[str, object]]:
    """Parse ``ps -Ao pid=,pcpu=,args=`` for active SheepShaver/QEMU processes."""
    active: list[dict[str, object]] = []
    for line in output.splitlines():
        fields = line.strip().split(None, 2)
        if len(fields) != 3:
            continue
        try:
            pid = int(fields[0])
            cpu_pct = float(fields[1])
        except ValueError:
            continue
        if pid in exclude_pids:
            continue
        command = fields[2]
        executable = Path(command.split(None, 1)[0]).name
        if executable not in ("SheepShaver", "qemu-system-ppc"):
            continue
        if cpu_pct >= ACTIVE_EMULATOR_CPU_PCT:
            active.append({"pid": pid, "cpu_pct": cpu_pct, "command": command})
    return active


def _shared_work_mode_allows_siblings() -> bool:
    return (
        os.environ.get("NS_E2E_WORK_AB") == "1"
        and os.environ.get("NS_BOOT_ADMITTED") != "exclusive"
        and not os.environ.get("NS_HOST_EXCLUSIVE_TOKEN")
    )


def host_contention_snapshot(
    exclude_pids: set[int] | frozenset[int] = frozenset(),
    *,
    allow_sibling_emulators: bool | None = None,
) -> dict[str, object]:
    """Capture competing emulators and host saturation without modifying them.

    Under exclusive/timing mode (``allow_sibling_emulators=False``), any
    competing emulator or host load above logical CPU capacity fails
    ``qualified``. Under shared work-count A/B mode (``allow_sibling_emulators=True``
    or ``NS_E2E_WORK_AB=1`` without exclusive admission), sibling ``SheepShaver``
    PIDs are recorded but do not fail ``qualified``.
    """
    allow_siblings = (
        _shared_work_mode_allows_siblings()
        if allow_sibling_emulators is None
        else bool(allow_sibling_emulators)
    )
    try:
        result = subprocess.run(
            ["ps", "-Ao", "pid=,pcpu=,args="],
            capture_output=True,
            text=True,
            timeout=5.0,
            check=False,
        )
        if result.returncode != 0:
            raise RuntimeError(result.stderr.strip() or f"ps exit {result.returncode}")
        active = parse_active_emulators(result.stdout, exclude_pids)
        sibling_sheepshaver = [
            entry
            for entry in active
            if Path(str(entry.get("command", "")).split(None, 1)[0]).name == "SheepShaver"
        ]
        disqualifying_emulators = (
            [entry for entry in active if entry not in sibling_sheepshaver]
            if allow_siblings
            else active
        )
        logical_cpus = os.cpu_count() or 1
        load_average = list(os.getloadavg())
        load_limit = logical_cpus * MAX_LOAD_PER_LOGICAL_CPU
        load_qualified = bool(load_average and load_average[0] <= load_limit)
        return {
            "captured_unix_s": time.time(),
            "logical_cpus": logical_cpus,
            "load_average": load_average,
            "load_1m_limit": load_limit,
            "load_qualified": load_qualified,
            "active_emulator_cpu_threshold_pct": ACTIVE_EMULATOR_CPU_PCT,
            "active_emulators": active,
            "sibling_emulators_allowed": allow_siblings,
            "sibling_sheepshaver": sibling_sheepshaver,
            "disqualifying_emulators": disqualifying_emulators,
            "qualified": (not disqualifying_emulators) and (allow_siblings or load_qualified),
            "error": "",
        }
    except Exception as exc:
        return {
            "captured_unix_s": time.time(),
            "logical_cpus": os.cpu_count(),
            "load_average": [],
            "load_1m_limit": 0.0,
            "load_qualified": False,
            "active_emulator_cpu_threshold_pct": ACTIVE_EMULATOR_CPU_PCT,
            "active_emulators": [],
            "sibling_emulators_allowed": allow_siblings,
            "sibling_sheepshaver": [],
            "disqualifying_emulators": [],
            "qualified": False,
            "error": str(exc),
        }


# ---------------------------------------------------------------------------
# Shared runner verdict & result.json helpers (PR 3a / PR 3b / PR 3c)
# ---------------------------------------------------------------------------


def write_result(artifacts: Path, result: dict[str, object]) -> None:
    """Persist formatted ``result.json`` inside ``artifacts``."""
    (Path(artifacts) / "result.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n"
    )


def _resolve_slot_owner(runner: Any) -> Any:
    if runner is None:
        return None
    if callable(getattr(runner, "slot_outcome", None)) or callable(
        getattr(runner, "report_log", None)
    ):
        return runner
    return getattr(runner, "_runner", None)


def record_pass(runner: Any, result: dict[str, object]) -> None:
    """Populate PASS ``verdict`` and ``slot_outcome`` using pinned slot ownership."""
    slot_owner = _resolve_slot_owner(runner)
    outcome = slot_owner.slot_outcome() if slot_owner is not None else None
    if outcome is not None:
        result["slot_outcome"] = outcome
    result["verdict"] = "PASS"


def _write_optional_tail(path: Path, log: str, result: dict[str, object]) -> None:
    try:
        path.write_text(log)
    except (OSError, ValueError) as exc:
        # A missing tail is diagnostic. The caller still owes result.json.
        result.setdefault("artifact_error", f"{type(exc).__name__}: {exc}")


def report_failure(
    runner: Any,
    artifacts: Path,
    result: dict[str, object],
    exc: Exception,
    *,
    label: str,
    log_name: str,
) -> int:
    """Record a failed run as ``FAIL`` (exit 1) or ``INCONCLUSIVE`` (exit 4)."""
    artifacts = Path(artifacts)
    result["error"] = str(exc)
    result["verdict"] = "FAIL"
    if isinstance(exc, ocr.OcrUnmeasured):
        # OCR may confirm, never refute (sse2e/ocr.py): an unreadable or non-matching
        # reading is INCONCLUSIVE, retaining the boot log for diagnosis.
        result["verdict"] = "INCONCLUSIVE"
        result["ocr_unmeasured"] = str(exc)
    slot_owner = _resolve_slot_owner(runner)
    lease_failure = isinstance(exc, session_mod.LifecycleLeaseError)
    if lease_failure:
        record = session_mod.classify_lease_refusal(_lease_owner(runner), exc)
        if record["verdict"] == "FAIL":
            result.update(record)
        else:
            result["verdict"] = "INCONCLUSIVE"
            result["lease_refusal"] = str(exc)
            result.pop("slot_outcome", None)
            if "guest_exit_refusal" in record:
                result["guest_exit_refusal"] = record["guest_exit_refusal"]
            # Custody was never established or was lost. Skip even optional
            # receipts because the slot could already belong to another run.
            slot_owner = None
    if slot_owner is not None:
        # Once the action proves an owned exit, log collection is a refresh:
        # a later refusal records missing evidence and preserves that verdict.
        log = (slot_owner.report_log(result, refresh=True) if lease_failure
               else slot_owner.report_log(result))
        if log is not None:
            _write_optional_tail(artifacts / log_name, log, result)
    write_result(artifacts, result)
    if result["verdict"] == "INCONCLUSIVE":
        reason = result.get("lease_refusal", result.get("ocr_unmeasured", str(exc)))
        print(f"INCONCLUSIVE: {label}: {reason} (after: {exc})")
        print(f"artifacts: {artifacts}")
        return 4
    outcome = result.get("slot_outcome")
    suffix = (
        f" (slot EXIT={outcome['exit']} TIMED_OUT={int(outcome['timed_out'])})"
        if isinstance(outcome, dict)
        else ""
    )
    print(f"FAIL: {label}: {exc}{suffix}")
    print(f"artifacts: {artifacts}")
    return 1


def refresh_failure(
    runner: Any,
    artifacts: Path,
    result: dict[str, object],
    *,
    log_name: str,
) -> None:
    """After ``terminate()``, refresh a ``FAIL`` run's log tail and ``slot_outcome``."""
    if result.get("verdict") != "FAIL":
        return
    slot_owner = _resolve_slot_owner(runner)
    if slot_owner is None:
        return
    log = slot_owner.report_log(result, refresh=True)
    if log is not None:
        _write_optional_tail(Path(artifacts) / log_name, log, result)
    write_result(artifacts, result)


# ---------------------------------------------------------------------------
# Layer-4 typed journey runner
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class JourneyStep:
    """One named, typed step inside a ``JourneySpec``."""

    name: str
    action: Callable[["JourneyContext"], Any]
    description: str = ""
    check_guards: bool = False
    capture_after: bool = False
    capture_stem: str | None = None


@dataclass(frozen=True)
class JourneySpec:
    """Ordered, typed Python journey specification (no custom YAML/DSL)."""

    name: str
    steps: tuple[JourneyStep, ...]
    profile: str = ""
    metadata: dict[str, Any] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if not self.name or not self.name.strip():
            raise ValueError("JourneySpec.name must be non-empty")
        if not self.steps:
            raise ValueError(f"JourneySpec {self.name!r} must define at least one step")
        seen: set[str] = set()
        for step in self.steps:
            if not step.name or not step.name.strip():
                raise ValueError("JourneyStep.name must be non-empty")
            if step.name in seen:
                raise ValueError(
                    f"duplicate JourneyStep name {step.name!r} in journey {self.name!r}"
                )
            seen.add(step.name)


@dataclass(frozen=True)
class JourneyStepResult:
    """Measured outcome, timing, and optional artifacts for one executed step."""

    name: str
    status: str  # "PASS" | "FAIL" | "UNMEASURED"
    elapsed_s: float
    value: Any = None
    error: str = ""
    verdict_class: str = ""
    bundle_dir: Path | None = None
    artifacts: dict[str, Any] = field(default_factory=dict)

    def to_dict(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "status": self.status,
            "elapsed_s": round(self.elapsed_s, 6),
            "error": self.error,
            "verdict_class": self.verdict_class,
            "bundle_dir": str(self.bundle_dir) if self.bundle_dir is not None else None,
            "artifacts": dict(self.artifacts),
        }


@dataclass
class JourneyContext:
    """Mutable per-run execution context passed to every ``JourneyStep.action``."""

    session: Any = None
    driver: driver_mod.UiDriver | Any = None
    artifacts_dir: Path | None = None
    dump_dir: Path | None = None
    workload: Workload | None = None
    state: dict[str, Any] = field(default_factory=dict)
    clock: Callable[[], float] = field(default_factory=lambda: time.monotonic)
    sleep: Callable[[float], None] = field(default_factory=lambda: time.sleep)
    _finder: finder_mod.Finder | None = field(default=None, init=False, repr=False)

    def __post_init__(self) -> None:
        if self.artifacts_dir is not None:
            self.artifacts_dir = Path(self.artifacts_dir)
        if self.dump_dir is None and self.session is not None:
            sess_dump = getattr(self.session, "dump_dir", None)
            if sess_dump is not None:
                self.dump_dir = Path(sess_dump)
        elif self.dump_dir is not None:
            self.dump_dir = Path(self.dump_dir)

    @property
    def vnc(self) -> Any:
        if self.driver is not None:
            return self.driver.vnc
        if self.session is not None:
            return self.session.vnc
        raise RuntimeError("JourneyContext has no driver or session VNC client")

    @property
    def finder(self) -> finder_mod.Finder:
        if self._finder is None:
            target = self.driver if self.driver is not None else self.session
            self._finder = finder_mod.Finder(
                target,
                session=self.session,
                dump_dir=self.dump_dir,
                artifacts_dir=self.artifacts_dir,
                clock=self.clock,
                sleep=self.sleep,
            )
        return self._finder

    def log_text(self) -> str:
        if self.session is not None and callable(getattr(self.session, "log_text", None)):
            return self.session.log_text()
        if self.driver is not None and callable(getattr(self.driver, "_read_log", None)):
            text = self.driver._read_log()
            if text is not None:
                return text
        return ""

    def log_cursor(self) -> int:
        return len(self.log_text().splitlines())

    def capture(self, stem: str, *, runner: Any = None) -> uidump.Snapshot | None:
        if self.artifacts_dir is None:
            return None
        vnc_client = None
        if self.driver is not None:
            vnc_or_none = getattr(self.driver, "_vnc_or_none", None)
            vnc_client = (
                vnc_or_none() if callable(vnc_or_none) else getattr(self.driver, "vnc", None)
            )
        if vnc_client is None and self.session is not None:
            vnc_client = (
                getattr(self.session, "console", None)
                or getattr(self.session, "vnc", None)
                or getattr(self.session, "_console_client", None)
                or getattr(self.session, "_vnc_client", None)
            )
        effective_runner = runner if runner is not None else self.session
        return capture_state(
            vnc_client,
            self.dump_dir,
            self.artifacts_dir,
            stem,
            runner=effective_runner,
            driver=self.driver,
        )

    def enforce_guards(
        self,
        *,
        step: str = "guard_check",
        snapshot: uidump.Snapshot | None = None,
        since_line: int = 0,
    ) -> list[guards.GuardFinding]:
        if self.driver is not None and callable(getattr(self.driver, "enforce_guards", None)):
            return self.driver.enforce_guards(
                step=step,
                snapshot=snapshot,
                since_line=since_line,
            )
        return []


@dataclass
class JourneyResult:
    """Structured verdict, step timings, and failure/lease receipts for a journey."""

    name: str
    verdict: str  # "PASS" | "FAIL" | "UNMEASURED"
    exit_code: int  # 0 (PASS), 1 (FAIL), 4 (UNMEASURED)
    elapsed_s: float
    steps: list[JourneyStepResult] = field(default_factory=list)
    failed_step: str | None = None
    reason: str = ""
    lease_refusal: dict[str, Any] | None = None
    bundle_dir: Path | None = None
    state: dict[str, Any] = field(default_factory=dict)

    @property
    def ok(self) -> bool:
        return self.verdict == "PASS" and self.exit_code == 0

    def to_dict(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "verdict": self.verdict,
            "exit_code": self.exit_code,
            "elapsed_s": round(self.elapsed_s, 6),
            "failed_step": self.failed_step,
            "reason": self.reason,
            "lease_refusal": self.lease_refusal,
            "bundle_dir": str(self.bundle_dir) if self.bundle_dir is not None else None,
            "steps": [step.to_dict() for step in self.steps],
        }


def _lease_owner(session: Any) -> Any:
    """Resolve the underlying SlotRunner (if any) without triggering unstarted-runner errors."""
    if session is None:
        return None
    if callable(getattr(session, "guest_exit_outcome", None)):
        return session
    return getattr(session, "_runner", None)


def _try_driver_failure_bundle(
    ctx: JourneyContext,
    *,
    step: str,
    reason: str,
    verdict_class: str,
) -> failure_bundle.FailureBundle | None:
    if ctx.artifacts_dir is None or ctx.driver is None:
        return None
    if not getattr(ctx.driver, "capture_bundle_on_failure", True):
        return None
    capture_fn = getattr(ctx.driver, "capture_failure", None)
    if not callable(capture_fn):
        return None
    try:
        return capture_fn(step=step, reason=reason, verdict_class=verdict_class)
    except Exception:
        return None


class JourneyRunner:
    """Execute a ``JourneySpec`` step-by-step with guard/bundle/lease handling."""

    def __init__(self, *, capture_bundle_on_step_error: bool = True) -> None:
        self.capture_bundle_on_step_error = capture_bundle_on_step_error

    def run(self, spec: JourneySpec, ctx: JourneyContext) -> JourneyResult:
        started = ctx.clock()
        step_results: list[JourneyStepResult] = []
        for step in spec.steps:
            step_start = ctx.clock()
            step_artifacts: dict[str, Any] = {}
            try:
                value = step.action(ctx)
                if step.check_guards:
                    ctx.enforce_guards(step=step.name)
                if step.capture_after and ctx.artifacts_dir is not None:
                    stem = step.capture_stem or failure_bundle.sanitize_step_slug(step.name)
                    snap = ctx.capture(stem)
                    step_artifacts["capture_stem"] = stem
                    step_artifacts["snapshot_captured"] = snap is not None
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status="PASS",
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        value=value,
                        artifacts=step_artifacts,
                    )
                )
            except session_mod.LifecycleLeaseError as exc:
                record = session_mod.classify_lease_refusal(_lease_owner(ctx.session), exc)
                verdict = "FAIL" if record.get("verdict") == "FAIL" else "UNMEASURED"
                exit_code = 1 if verdict == "FAIL" else 4
                reason = str(record.get("reason") or exc)
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status=verdict,
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        error=reason,
                        verdict_class=verdict,
                        artifacts=step_artifacts,
                    )
                )
                return JourneyResult(
                    name=spec.name,
                    verdict=verdict,
                    exit_code=exit_code,
                    elapsed_s=max(0.0, ctx.clock() - started),
                    steps=step_results,
                    failed_step=step.name,
                    reason=reason,
                    lease_refusal=record,
                    state=ctx.state,
                )
            except guards.GuardTrippedError as exc:
                verdict = "UNMEASURED" if exc.verdict_class == "UNMEASURED" else "FAIL"
                exit_code = 4 if verdict == "UNMEASURED" else 1
                bundle_dir = exc.bundle.bundle_dir if exc.bundle is not None else None
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status=verdict,
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        error=str(exc),
                        verdict_class=verdict,
                        bundle_dir=bundle_dir,
                        artifacts=step_artifacts,
                    )
                )
                return JourneyResult(
                    name=spec.name,
                    verdict=verdict,
                    exit_code=exit_code,
                    elapsed_s=max(0.0, ctx.clock() - started),
                    steps=step_results,
                    failed_step=step.name,
                    reason=str(exc),
                    bundle_dir=bundle_dir,
                    state=ctx.state,
                )
            except (ocr.OcrUnmeasured, shared_driver.SharedDriverError) as exc:
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status="UNMEASURED",
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        error=str(exc),
                        verdict_class="UNMEASURED",
                        artifacts=step_artifacts,
                    )
                )
                return JourneyResult(
                    name=spec.name,
                    verdict="UNMEASURED",
                    exit_code=4,
                    elapsed_s=max(0.0, ctx.clock() - started),
                    steps=step_results,
                    failed_step=step.name,
                    reason=str(exc),
                    state=ctx.state,
                )
            except waits.GuestExitedError as exc:
                bundle_dir = exc.bundle.bundle_dir if exc.bundle is not None else None
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status="FAIL",
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        error=str(exc),
                        verdict_class="FAIL",
                        bundle_dir=bundle_dir,
                        artifacts=step_artifacts,
                    )
                )
                return JourneyResult(
                    name=spec.name,
                    verdict="FAIL",
                    exit_code=1,
                    elapsed_s=max(0.0, ctx.clock() - started),
                    steps=step_results,
                    failed_step=step.name,
                    reason=str(exc),
                    bundle_dir=bundle_dir,
                    state=ctx.state,
                )
            except Exception as exc:
                bundle = getattr(exc, "bundle", None)
                if bundle is None and self.capture_bundle_on_step_error:
                    bundle = _try_driver_failure_bundle(
                        ctx,
                        step=step.name,
                        reason=str(exc),
                        verdict_class="FAIL",
                    )
                bundle_dir = bundle.bundle_dir if bundle is not None else None
                step_results.append(
                    JourneyStepResult(
                        name=step.name,
                        status="FAIL",
                        elapsed_s=max(0.0, ctx.clock() - step_start),
                        error=str(exc),
                        verdict_class="FAIL",
                        bundle_dir=bundle_dir,
                        artifacts=step_artifacts,
                    )
                )
                return JourneyResult(
                    name=spec.name,
                    verdict="FAIL",
                    exit_code=1,
                    elapsed_s=max(0.0, ctx.clock() - started),
                    steps=step_results,
                    failed_step=step.name,
                    reason=str(exc),
                    bundle_dir=bundle_dir,
                    state=ctx.state,
                )

        return JourneyResult(
            name=spec.name,
            verdict="PASS",
            exit_code=0,
            elapsed_s=max(0.0, ctx.clock() - started),
            steps=step_results,
            state=ctx.state,
        )
