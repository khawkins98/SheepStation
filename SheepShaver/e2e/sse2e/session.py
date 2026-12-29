"""Layer 1 guest session lifecycle, slot-lease binding, admission, and media helpers.

Single owner of guest process lifecycle, outer boot admission, slot-lease
validation/revalidation, host-exclusive benchmark leases, per-run private
disk cloning, Software Update schedule editing, and the ``GuestSession`` facade
(including in-process same-PID Restart and pluggable snapshot transport).
"""
from __future__ import annotations

import datetime as dt
import hashlib
import inspect
import json
import os
import queue
import re
import shlex
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
import types
import uuid
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Mapping, Protocol, runtime_checkable

E2E_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER = E2E_DIR.parent
REPO = SHEEPSHAVER.parent
TOOLS_DIR = SHEEPSHAVER / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import ns_flock  # noqa: E402
from sheeplib import host_load  # noqa: E402

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (  # noqa: E402
    config,
    guest_software_update,
    native_nvram,
    newworld,
    ports,
    rpc,
    shutdown_wait,
    uidump,
    vm_policy,
)
from sse2e.vnc import RpcConsole, Vnc  # noqa: E402


SHEEP = TOOLS_DIR / "sheep"
APM_TOOL = TOOLS_DIR / "apm-tool"
EMULATOR = SHEEPSHAVER / "src" / "Unix" / "SheepShaver"
_REAL_POPEN = subprocess.Popen
_REAL_PERF_COUNTER = time.perf_counter
LEGACY_BENCH = Path("/Users/Shared/macemu/e2e-macos9-mini-boot.dsk")
BENCHMARK_PROFILE = "newworld-e2e"

ENV_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
UNSET_TREATMENT_VALUE = "__UNSET__"
HEARTBEAT_QUIET_ENV = "NS_JIT_NO_HEARTBEAT"
REQUIRE_HEARTBEAT_QUIET_ENV = "NS_E2E_REQUIRE_HEARTBEAT_QUIET"

DEFAULT_SLOT_CRASH_REPORT_WAIT_S = 10
SLOT_TEARDOWN_MARGIN_S = 20.0
SLOT_EXIT_LINE_RE = re.compile(
    r"^SLOT=(?P<slot>\d+) RUNDIR=(?P<rundir>.+?) EXIT=(?P<exit>\d+) "
    r"TIMED_OUT=(?P<timed_out>[01]) LOG=")
LEASE_EXIT_STATUS_RE = re.compile(r"^(?P<exit>\d+)(?P<timed_out> \(timed out\))?$")

HOST_EXCLUSIVE_ROOT = Path("/tmp/ns-boot-flock")
HOST_EXCLUSIVE_PLUMBING_ENV = frozenset({
    "NS_HOST_EXCLUSIVE_ROOT",
    "NS_HOST_EXCLUSIVE_TOKEN",
    "NS_HOST_EXCLUSIVE_EVIDENCE",
})

FULL_COPY_HEADROOM = 8 << 30
SU_MODES = ("off", "as-installed")

from sse2e._rpc_schema import METHOD_UI_SNAPSHOT  # noqa: E402

READY_MARKER = "[READY] desktop settled"
RESET_ACK_MARKER = "[CUDA] authentic guest RESET acknowledged"
CUDA_UNWIND_MARKER = "[CUDA] authentic guest RESET acknowledged; unwinding CPU"
PMU_RESET_ACK_MARKER = "[PMU] authentic guest RESET acknowledged"
PMU_UNWIND_MARKER = "[PMU] authentic guest RESET acknowledged; unwinding CPU"
RESTART_REBIND_MARKER = "[RESTART] machine reset/rebind complete"
NVRAM_RESTART_RETAINED_MARKER = "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained"
POWERDOWN_ACK_MARKER = "[CUDA] authentic guest POWERDOWN acknowledged"
PMU_POWERDOWN_ACK_MARKER = "[PMU] authentic guest POWERDOWN acknowledged"


def _find_reset_unwind(text: str, start: int = 0) -> tuple[int, str] | None:
    best: tuple[int, str] | None = None
    for marker in (CUDA_UNWIND_MARKER, PMU_UNWIND_MARKER):
        idx = text.find(marker, start)
        if idx >= 0 and (best is None or idx < best[0]):
            best = (idx, marker)
    return best


def _has_reset_ack(text: str) -> bool:
    return RESET_ACK_MARKER in text or PMU_RESET_ACK_MARKER in text


def _has_powerdown_ack(text: str) -> bool:
    return POWERDOWN_ACK_MARKER in text or PMU_POWERDOWN_ACK_MARKER in text


# The engine tags power receipts with the machine's power controller: Cuda on desktop
# NewWorld Macs, PMU on the PowerBook profile (#37), which the app picks by default on a
# battery-powered host. Runners count either; neither tag proves anything the other does not.
POWERDOWN_ACK_MARKERS = (POWERDOWN_ACK_MARKER, PMU_POWERDOWN_ACK_MARKER)
RESET_ACK_MARKERS = (RESET_ACK_MARKER, PMU_RESET_ACK_MARKER)


def powerdown_ack_count(text: str) -> int:
    """Authentic guest POWERDOWN receipts in ``text``, Cuda or PMU."""
    return sum(text.count(marker) for marker in POWERDOWN_ACK_MARKERS)


def reset_ack_count(text: str) -> int:
    """Authentic guest RESET receipts in ``text``, Cuda or PMU."""
    return sum(text.count(marker) for marker in RESET_ACK_MARKERS)


def install_shim_module(module_name: str, target: object, names: frozenset[str] | set[str]) -> None:
    """Forward attribute writes on a backwards-compatible runner shim to ``target``.

    Legacy tests frequently call ``monkeypatch.setattr(run_newworld, "_host_processes", ...)``
    or ``monkeypatch.setattr(run_photoshop_smoke, "_shared_boot_admission", ...)``.
    Forwarding writes for moved symbols keeps those monkeypatches effective on
    ``sse2e.session`` without introducing any ``sse2e -> run_*`` import edge.
    """
    mod = sys.modules.get(module_name)
    if mod is None:
        return
    forward_names = frozenset(names)

    class _ShimModule(types.ModuleType):
        def __setattr__(self, name: str, value: object) -> None:
            super().__setattr__(name, value)
            if name in forward_names:
                setattr(target, name, value)

        def __delattr__(self, name: str) -> None:
            super().__delattr__(name)
            if name in forward_names and hasattr(target, name):
                delattr(target, name)

    mod.__class__ = _ShimModule


class HostExclusiveError(RuntimeError):
    """The host could not provide trustworthy isolation evidence."""


class BootAdmissionError(RuntimeError):
    """The opt-in shared arm has no provable outer boot token."""


class CloneRefused(RuntimeError):
    """The full-copy fallback would leave less than FULL_COPY_HEADROOM free."""


def _host_processes() -> dict[int, dict[str, object]]:
    """Return a process census with cumulative CPU time, never ps's averaged %CPU."""
    try:
        proc = subprocess.run(
            ["ps", "-ww", "-axo", "pid=,ppid=,time=,stat=,command="],
            capture_output=True, text=True, errors="replace", timeout=30, check=False,
        )
    except subprocess.TimeoutExpired as exc:
        raise HostExclusiveError("host process census timed out") from exc
    if proc.returncode != 0:
        raise HostExclusiveError("host process census failed")
    processes: dict[int, dict[str, object]] = {}
    for line in proc.stdout.splitlines():
        fields = line.strip().split(None, 4)
        if len(fields) != 5:
            continue
        try:
            pid, ppid = int(fields[0]), int(fields[1])
            cpu_seconds = _parse_ps_cpu_time(fields[2])
        except ValueError:
            continue
        processes[pid] = {
            "pid": pid,
            "ppid": ppid,
            "cpu_seconds": cpu_seconds,
            "stat": fields[3],
            "command": fields[4],
        }
    return processes


def _parse_ps_cpu_time(value: str) -> float:
    """Parse macOS ps `time` (`[[dd-]hh:]mm:ss.cc`) into CPU seconds."""
    day_parts = value.split("-", 1)
    days = 0
    clock = value
    if len(day_parts) == 2:
        days, clock = int(day_parts[0]), day_parts[1]
    parts = clock.split(":")
    if len(parts) == 2:
        hours = 0
        minutes, seconds = int(parts[0]), float(parts[1])
    elif len(parts) == 3:
        hours, minutes, seconds = int(parts[0]), int(parts[1]), float(parts[2])
    else:
        raise ValueError(f"unrecognized ps CPU time {value!r}")
    return days * 86400.0 + hours * 3600.0 + minutes * 60.0 + seconds


def _interval_process_cpu(
    previous: dict[int, dict[str, object]],
    current: dict[int, dict[str, object]],
    elapsed: float,
) -> dict[int, float]:
    """Return per-process core percentage consumed between two censuses."""
    if elapsed <= 0:
        raise HostExclusiveError("host CPU census interval was not positive")
    result: dict[int, float] = {}
    for pid, process in current.items():
        current_seconds = float(process.get("cpu_seconds", 0.0))
        old_process = previous.get(pid)
        old_seconds = (
            float(old_process.get("cpu_seconds", 0.0))
            if old_process is not None else 0.0
        )
        delta = current_seconds - old_seconds
        if delta < 0:
            delta = current_seconds
        result[pid] = max(0.0, delta) / elapsed * 100.0
    return result


def _top_other_consumers(
    processes: dict[int, dict[str, object]],
    interval_cpu: dict[int, float],
    owner_pid: int,
    limit: int = 3,
) -> list[dict[str, object]]:
    """Name the processes responsible for the unrelated load."""
    ranked = sorted(
        (
            (cpu, pid)
            for pid, cpu in interval_cpu.items()
            if cpu > 0.0 and not _is_descendant(pid, owner_pid, processes)
        ),
        reverse=True,
    )
    top: list[dict[str, object]] = []
    for cpu, pid in ranked[:limit]:
        command = str(processes.get(pid, {}).get("command", ""))
        top.append({
            "pid": pid,
            "cpu_percent": round(cpu, 1),
            "command": command.split(None, 1)[0] if command else "",
        })
    return top


def _describe_consumers(consumers: list[dict[str, object]]) -> str:
    if not consumers:
        return "no unrelated process accounted for it"
    return ", ".join(
        f"{entry['command']} (pid {entry['pid']}) {entry['cpu_percent']}%"
        for entry in consumers
    )


def _is_emulator_process(process: dict[str, object]) -> bool:
    command = str(process.get("command", ""))
    executable = command.split(None, 1)[0] if command else ""
    name = Path(executable).name
    return name == "SheepShaver" or name.startswith("qemu-system-ppc")


def _is_descendant(
    pid: int,
    ancestor: int,
    processes: dict[int, dict[str, object]],
) -> bool:
    seen: set[int] = set()
    current = pid
    while current and current not in seen:
        if current == ancestor:
            return True
        seen.add(current)
        process = processes.get(current)
        if process is None:
            return False
        current = int(process.get("ppid", 0))
    return False


_DEFAULT_HOST_PROCESSES = _host_processes


def _sample_pcore_snapshot() -> host_load.CpuLoadSnapshot | None:
    try:
        return host_load.sample_processor_load()
    except host_load.HostLoadError:
        return None


def _sample_rusage_snapshot(pid: int) -> host_load.PidRusageSnapshot | None:
    try:
        return host_load.sample_pid_rusage(pid)
    except host_load.HostLoadError:
        return None


def _thermal_snapshot() -> str:
    try:
        proc = subprocess.run(
            ["pmset", "-g", "therm"], capture_output=True, text=True, check=False,
        )
    except OSError:
        return "unavailable"
    return (proc.stdout or proc.stderr).strip()


def host_exclusive_evidence() -> dict[str, object] | None:
    path = os.environ.get("NS_HOST_EXCLUSIVE_EVIDENCE", "")
    if not path:
        return None
    try:
        value = json.loads(Path(path).read_text())
    except (OSError, json.JSONDecodeError):
        return {"mode": "host-exclusive", "evidence_error": "unreadable"}
    return value if isinstance(value, dict) else None


def apply_host_exclusive_verdict(
    result: dict[str, object],
    verdict: str,
    reason: str,
    code: int,
    *,
    evidence: dict[str, object] | None = None,
) -> tuple[str, str, int]:
    """Embed isolation provenance and reject timing contaminated by another emulator."""
    evidence = evidence if evidence is not None else host_exclusive_evidence()
    if evidence is None:
        return verdict, reason, code
    result["host_exclusive"] = evidence
    if evidence.get("evidence_error"):
        return ("INCONCLUSIVE", "machine-wide benchmark isolation evidence was unreadable", 4)
    if evidence.get("load_policy") == "record-only":
        return ("INCONCLUSIVE", "functional record-only admission does not qualify benchmark timing", 4)
    if evidence.get("mode") == "host-observed-busy":
        return verdict, reason, code
    foreign = evidence.get("foreign_emulators", [])
    if isinstance(foreign, list) and foreign:
        return ("INCONCLUSIVE", "machine-wide benchmark lease observed a foreign emulator", 4)
    if evidence.get("sustained_other_cpu"):
        return ("INCONCLUSIVE", "machine-wide benchmark lease observed sustained unrelated CPU load", 4)
    return verdict, reason, code


def host_exclusive_claim_qualified(result: dict[str, object], code: int) -> bool:
    """Require affirmative lease admission before publishing a measured claim."""
    evidence = result.get("host_exclusive")
    return bool(
        code == 0
        and isinstance(evidence, dict)
        and evidence.get("admitted_at")
        and evidence.get("load_policy") != "record-only"
        and not evidence.get("evidence_error")
        and not evidence.get("foreign_emulators")
        and not evidence.get("sustained_other_cpu")
    )


def host_exclusive_contamination_reason(result: dict[str, object]) -> str:
    """Name lease contamination that cannot be repaired by later batch runs."""
    evidence = result.get("host_exclusive")
    if not isinstance(evidence, dict):
        return ""
    if evidence.get("evidence_error"):
        return "machine-wide benchmark isolation evidence became unreadable"
    if evidence.get("foreign_emulators"):
        return "machine-wide benchmark lease observed a foreign emulator"
    if evidence.get("sustained_other_cpu"):
        return "machine-wide benchmark lease observed sustained unrelated CPU load"
    return ""


def observer_claim_qualified(result: dict[str, object], code: int) -> bool:
    """Require a bound campaign whose measured busy-host pairs are comparable."""
    return bool(
        result.get("comparison_kind") == "observer_campaign"
        and result.get("same_binary") is True
        and result.get("same_baseline_contract") is True
        and result.get("same_measured_scenario") is True
        and result.get("complete_measurements") is True
        and result.get("calibration_resolves_floor") is True
        and result.get("host_load_comparable") is True
        and host_exclusive_claim_qualified(result, code)
    )


def _pid_is_ancestor(pid: int) -> bool:
    """Whether `pid` is this process or one of its ancestors (walks ppid via ps)."""
    cursor = os.getpid()
    for _ in range(256):
        if cursor == pid:
            return True
        if cursor <= 1:
            return False
        try:
            parent = int(
                subprocess.run(
                    ["ps", "-o", "ppid=", "-p", str(cursor)],
                    capture_output=True, text=True, errors="replace", timeout=30,
                ).stdout.strip() or 0
            )
        except (ValueError, subprocess.TimeoutExpired):
            return False
        if parent == cursor:
            return False
        cursor = parent
    return False


def ns_boot_lock_blocks_exclusive() -> bool:
    """True while a legacy pre-PR `/tmp/ns-boot-lock/owner` exclusive run holds its lock."""
    if os.environ.get("NS_BOOT_ADMITTED") == "exclusive":
        return False
    legacy_root = Path(os.environ.get("NS_BOOT_LOCK_ROOT", "/tmp/ns-boot-lock"))
    return ns_flock.legacy_boot_lock_live(legacy_root) is not None


class HostExclusiveLease:
    """Acquire the unified exclusive boot flock, drain emulators, and monitor host CPU (#39)."""

    def __init__(
        self,
        *,
        idle_seconds: float,
        max_other_cpu: float,
        wait_seconds: float,
        root: Path | None = None,
        admit_busy: bool = False,
        calibrated_load: bool = False,
        record_load_only: bool = False,
        max_pcore_non_self_busy: float = host_load.PCORE_NON_SELF_CONFOUND_MIN,
        pcore_sampler: Callable[[float, float], dict[str, object] | None] | None = None,
        rusage_sampler: Callable[[int], host_load.PidRusageSnapshot | None] | None = None,
    ):
        self.root = (
            root
            or ns_flock.boot_flock_root(default=HOST_EXCLUSIVE_ROOT)
        ).absolute()
        self.lock = self.root / "lock"
        self.idle_seconds = idle_seconds
        self.max_other_cpu = max_other_cpu
        self.max_pcore_non_self_busy = max_pcore_non_self_busy
        self._pcore_sampler = pcore_sampler
        self._rusage_sampler = rusage_sampler
        self.wait_seconds = wait_seconds
        self.admit_busy = admit_busy
        self.calibrated_load = calibrated_load
        self.record_load_only = record_load_only
        self.owner_pid = os.getpid()
        self.token = f"{self.owner_pid}-{uuid.uuid4().hex}"
        self._flock_pool: ns_flock.FlockPool | None = None
        self._holders_fd: int | None = None
        self._root_fd: int | None = None
        self._owns_token_files: bool = False
        self._token_name: str | None = None
        self._evidence_name: str | None = None
        self._evidence_dir: Path | None = None
        self.evidence_path = self.root / f"evidence.{self.owner_pid}.json"
        self._previous_env: dict[str, str | None] = {}
        self._stop = threading.Event()
        self._monitor: threading.Thread | None = None
        self.evidence: dict[str, object] = {
            "mode": "host-observed-busy" if admit_busy else "host-exclusive",
            "owner_pid": self.owner_pid,
            "token": self.token,
            "admission_window_seconds_required": idle_seconds,
            "load_policy": (
                "record-only" if record_load_only else
                "calibrated-pair-matching" if calibrated_load else "fixed-ceiling"
            ),
            "max_other_cpu_percent": (
                None if calibrated_load or record_load_only else max_other_cpu
            ),
            "max_pcore_non_self_busy": (
                None if calibrated_load or record_load_only else max_pcore_non_self_busy
            ),
            "cpu_observable": (
                "dynamic IODeviceTree P-core Mach host_processor_info + "
                "XNU RUSAGE_INFO_V4 + per-process ps CPU delta"
            ),
            "admission_samples": [],
            "runtime_samples": [],
            "runtime_sample_count": 0,
            "foreign_emulators": [],
        }
        if admit_busy:
            self.evidence["admission_policy"] = (
                "coordinator lease only; unrelated CPU is measured, not rejected"
            )

    @staticmethod
    def _pid_alive(pid: int) -> bool:
        return ns_flock.pid_alive(pid)

    def _write_evidence(self) -> None:
        payload = json.dumps(self.evidence, indent=2, sort_keys=True) + "\n"
        if self._holders_fd is not None and self._evidence_name is not None:
            ns_flock.write_atomic_entry(self._holders_fd, self._evidence_name, payload, mode=0o644)
            return
        # Direct unit tests invoking _wait_for_idle() without __enter__() use a
        # private tmp_path root; still refuse symlinks via write_atomic_entry.
        parent_fd = ns_flock.open_trusted_root(
            self.evidence_path.parent, create=True, shared_sticky=False
        )
        try:
            ns_flock.write_atomic_entry(parent_fd, self.evidence_path.name, payload, mode=0o644)
        finally:
            os.close(parent_fd)

    def _foreign_emulators(
        self, processes: dict[int, dict[str, object]],
    ) -> list[dict[str, object]]:
        return [
            process
            for pid, process in processes.items()
            if _is_emulator_process(process) and not _is_descendant(pid, self.owner_pid, processes)
        ]

    def _own_emulators(
        self, processes: dict[int, dict[str, object]],
    ) -> list[int]:
        return [
            int(pid)
            for pid, process in processes.items()
            if _is_emulator_process(process) and _is_descendant(pid, self.owner_pid, processes)
        ]

    def _use_live_mach_pcore(self) -> bool:
        return self._pcore_sampler is not None or _host_processes is _DEFAULT_HOST_PROCESSES

    def _sample_rusage_for_own(self, pid: int) -> host_load.PidRusageSnapshot | None:
        if self._rusage_sampler is not None:
            return self._rusage_sampler(pid)
        if _host_processes is not _DEFAULT_HOST_PROCESSES:
            return None
        return _sample_rusage_snapshot(pid)

    def _evaluate_pcore_and_rusage(
        self,
        *,
        processes: dict[int, dict[str, object]],
        interval_cpu: dict[int, float],
        interval_s: float,
        real_dt: float,
        prev_cpu_snap: host_load.CpuLoadSnapshot | None,
        prev_rusage: dict[int, host_load.PidRusageSnapshot],
    ) -> tuple[dict[str, object], host_load.CpuLoadSnapshot | None, dict[int, host_load.PidRusageSnapshot]]:
        self_cpu_s = sum(
            interval_cpu.get(pid, 0.0) / 100.0 * interval_s
            for pid in processes
            if _is_descendant(pid, self.owner_pid, processes)
        )
        pcore_info: dict[str, object] = {}
        next_cpu_snap = prev_cpu_snap
        if self._pcore_sampler is not None:
            sampled = self._pcore_sampler(interval_s, self_cpu_s)
            if sampled is not None:
                pcore_info.update(sampled)
        elif self._use_live_mach_pcore() and prev_cpu_snap is not None and real_dt >= 0.05:
            curr_cpu_snap = _sample_pcore_snapshot()
            if curr_cpu_snap is not None:
                next_cpu_snap = curr_cpu_snap
                try:
                    topo = host_load.resolve_cpu_topology()
                    occ = host_load.compute_pcore_occupancy(
                        prev_cpu_snap,
                        curr_cpu_snap,
                        topo.p_cores,
                        self_cpu_s=self_cpu_s,
                        d_wall_s=real_dt,
                    )
                    pcore_info.update({
                        "p_cores": list(occ.p_cores),
                        "pcore_busy_pct": occ.pcore_busy_pct,
                        "pcore_non_self_busy": occ.pcore_non_self_busy,
                        "overall_idle_pct": occ.overall_idle_pct,
                    })
                except host_load.HostLoadError:
                    pass

        next_rusage: dict[int, host_load.PidRusageSnapshot] = {}
        emu_confounded = False
        worst_starvation: float | None = None
        worst_cpu_share: float | None = None
        d_instructions_total = 0
        sampled_emu_pids: list[int] = []
        pcore_non_self = pcore_info.get("pcore_non_self_busy")
        pcore_non_self_val = float(pcore_non_self) if isinstance(pcore_non_self, (int, float)) else None
        for emu_pid in self._own_emulators(processes):
            curr_ru = self._sample_rusage_for_own(emu_pid)
            if curr_ru is None:
                continue
            next_rusage[emu_pid] = curr_ru
            prev_ru = prev_rusage.get(emu_pid)
            if prev_ru is None:
                continue
            try:
                delta = host_load.compute_rusage_delta(prev_ru, curr_ru)
            except host_load.HostLoadError:
                continue
            sampled_emu_pids.append(emu_pid)
            d_instructions_total += delta.d_instructions
            if worst_starvation is None or delta.starvation > worst_starvation:
                worst_starvation = delta.starvation
            if worst_cpu_share is None or delta.cpu_share < worst_cpu_share:
                worst_cpu_share = delta.cpu_share
            assessment = host_load.assess_load_confound(
                d_wall=delta.d_wall,
                d_cpu=delta.d_cpu,
                d_runnable=delta.d_runnable,
                pcore_non_self_busy=pcore_non_self_val,
                pcore_threshold=self.max_pcore_non_self_busy,
            )
            if assessment.confounded:
                emu_confounded = True

        if sampled_emu_pids:
            pcore_info["emu_pids"] = sampled_emu_pids
            pcore_info["emu_cpu_share"] = round(worst_cpu_share, 4) if worst_cpu_share is not None else None
            pcore_info["emu_starvation"] = round(worst_starvation, 4) if worst_starvation is not None else None
            pcore_info["emu_d_instructions"] = d_instructions_total
            pcore_info["emu_confounded"] = emu_confounded

        return pcore_info, next_cpu_snap, next_rusage

    def _wait_for_idle(self, deadline: float) -> None:
        idle_since: float | None = None
        previous = _host_processes()
        previous_at = time.monotonic()
        prev_perf = _REAL_PERF_COUNTER()
        prev_cpu_snap = _sample_pcore_snapshot() if (self._pcore_sampler is None and self._use_live_mach_pcore()) else None
        prev_rusage: dict[int, host_load.PidRusageSnapshot] = {}
        other_cpu = -1.0
        pcore_non_self: float | None = None
        consumers: list[dict[str, object]] = []
        while time.monotonic() < deadline:
            time.sleep(1.0)
            processes = _host_processes()
            sampled_at = time.monotonic()
            curr_perf = _REAL_PERF_COUNTER()
            interval_s = sampled_at - previous_at
            interval_cpu = _interval_process_cpu(previous, processes, interval_s)
            foreign = self._foreign_emulators(processes)
            other_cpu = round(
                sum(
                    interval_cpu.get(pid, 0.0)
                    for pid in processes
                    if not _is_descendant(pid, self.owner_pid, processes)
                ),
                1,
            )
            consumers = _top_other_consumers(processes, interval_cpu, self.owner_pid)
            pcore_info, prev_cpu_snap, prev_rusage = self._evaluate_pcore_and_rusage(
                processes=processes,
                interval_cpu=interval_cpu,
                interval_s=interval_s,
                real_dt=curr_perf - prev_perf,
                prev_cpu_snap=prev_cpu_snap,
                prev_rusage=prev_rusage,
            )
            raw_pcore = pcore_info.get("pcore_non_self_busy")
            pcore_non_self = float(raw_pcore) if isinstance(raw_pcore, (int, float)) else None
            emu_confounded = bool(pcore_info.get("emu_confounded", False))
            sample: dict[str, object] = {
                "at": dt.datetime.now(dt.timezone.utc).isoformat(),
                "other_cpu_percent": other_cpu,
                "sample_interval_seconds": round(interval_s, 3),
                "foreign_emulator_pids": [process["pid"] for process in foreign],
                "top_other_consumers": consumers,
                **pcore_info,
            }
            samples = self.evidence["admission_samples"]
            assert isinstance(samples, list)
            samples.append(sample)
            if len(samples) > 120:
                del samples[:-120]
            self._write_evidence()
            quiet_host = (
                (pcore_non_self <= self.max_pcore_non_self_busy and not emu_confounded)
                if pcore_non_self is not None
                else (other_cpu <= self.max_other_cpu)
            )
            if not foreign and (
                self.calibrated_load or self.record_load_only or quiet_host
            ):
                idle_since = idle_since or time.monotonic()
                if time.monotonic() - idle_since >= self.idle_seconds:
                    self.evidence["admitted_at"] = sample["at"]
                    self.evidence["admitted_other_cpu_percent"] = other_cpu
                    if pcore_non_self is not None:
                        self.evidence["admitted_pcore_non_self_busy"] = pcore_non_self
                    self._write_evidence()
                    return
            else:
                idle_since = None
            previous, previous_at, prev_perf = processes, sampled_at, curr_perf
        if self.calibrated_load or self.record_load_only:
            requirement = "no foreign emulator"
            detail = f"last sample other={other_cpu}%"
        elif pcore_non_self is not None:
            requirement = f"P-core non-self busy <= {self.max_pcore_non_self_busy:g}%"
            detail = f"last sample pcore_non_self_busy={pcore_non_self:.1f}%, other={other_cpu}% from {_describe_consumers(consumers)}"
        else:
            requirement = f"other CPU <= {self.max_other_cpu}%"
            detail = f"last sample {other_cpu}% from {_describe_consumers(consumers)}"
        raise TimeoutError(
            "host did not reach the required exclusive admission window "
            f"(needed {requirement}; {detail})"
        )

    def _monitor_host(self) -> None:
        known: set[int] = set()
        over_limit_streak = 0
        try:
            previous = _host_processes()
        except HostExclusiveError as exc:
            self.evidence["evidence_error"] = str(exc)
            self._write_evidence()
            return
        previous_at = time.monotonic()
        prev_perf = _REAL_PERF_COUNTER()
        prev_cpu_snap = _sample_pcore_snapshot() if (self._pcore_sampler is None and self._use_live_mach_pcore()) else None
        prev_rusage: dict[int, host_load.PidRusageSnapshot] = {}
        while not self._stop.wait(1.0):
            try:
                processes = _host_processes()
            except HostExclusiveError as exc:
                self.evidence["evidence_error"] = str(exc)
                self._write_evidence()
                return
            sampled_at = time.monotonic()
            curr_perf = _REAL_PERF_COUNTER()
            interval_s = sampled_at - previous_at
            try:
                interval_cpu = _interval_process_cpu(
                    previous, processes, interval_s
                )
            except HostExclusiveError as exc:
                self.evidence["evidence_error"] = str(exc)
                self._write_evidence()
                return
            foreign = self._foreign_emulators(processes)
            other_cpu = round(
                sum(
                    interval_cpu.get(pid, 0.0)
                    for pid in processes
                    if not _is_descendant(pid, self.owner_pid, processes)
                ),
                1,
            )
            consumers = _top_other_consumers(processes, interval_cpu, self.owner_pid)
            pcore_info, prev_cpu_snap, prev_rusage = self._evaluate_pcore_and_rusage(
                processes=processes,
                interval_cpu=interval_cpu,
                interval_s=interval_s,
                real_dt=curr_perf - prev_perf,
                prev_cpu_snap=prev_cpu_snap,
                prev_rusage=prev_rusage,
            )
            raw_pcore = pcore_info.get("pcore_non_self_busy")
            pcore_non_self = float(raw_pcore) if isinstance(raw_pcore, (int, float)) else None
            emu_confounded = bool(pcore_info.get("emu_confounded", False))
            sample: dict[str, object] = {
                "ordinal": int(self.evidence.get("runtime_sample_count", 0)) + 1,
                "at": dt.datetime.now(dt.timezone.utc).isoformat(),
                "other_cpu_percent": other_cpu,
                "sample_interval_seconds": round(interval_s, 3),
                "foreign_emulator_pids": [process["pid"] for process in foreign],
                "top_other_consumers": consumers,
                **pcore_info,
            }
            samples = self.evidence["runtime_samples"]
            assert isinstance(samples, list)
            self.evidence["runtime_sample_count"] = sample["ordinal"]
            samples.append(sample)
            if len(samples) > 600:
                del samples[:-600]
            over_limit = False
            if not self.calibrated_load and not self.record_load_only:
                if pcore_non_self is not None:
                    over_limit = (pcore_non_self > self.max_pcore_non_self_busy) or emu_confounded
                else:
                    over_limit = other_cpu > self.max_other_cpu
            if over_limit:
                over_limit_streak += 1
                if over_limit_streak >= 5:
                    self.evidence["sustained_other_cpu"] = True
                    self.evidence.setdefault("sustained_other_cpu_first_seen", sample["at"])
                    self.evidence.setdefault("sustained_other_cpu_consumers", consumers)
                    if pcore_non_self is not None:
                        self.evidence.setdefault("sustained_pcore_non_self_busy", pcore_non_self)
                    if emu_confounded:
                        self.evidence.setdefault("sustained_emu_starvation", True)
            else:
                over_limit_streak = 0
            rows = self.evidence["foreign_emulators"]
            assert isinstance(rows, list)
            for process in foreign:
                pid = int(process["pid"])
                if pid in known:
                    continue
                known.add(pid)
                rows.append({
                    **process,
                    "first_seen": dt.datetime.now(dt.timezone.utc).isoformat(),
                })
            self._write_evidence()
            previous, previous_at, prev_perf = processes, sampled_at, curr_perf

    def __enter__(self) -> "HostExclusiveLease":
        deadline = time.monotonic() + self.wait_seconds
        if "NS_BOOT_LOCK_ROOT" in os.environ:
            legacy_root: Path | None = Path(os.environ["NS_BOOT_LOCK_ROOT"])
        elif self.root == HOST_EXCLUSIVE_ROOT.absolute():
            legacy_root = Path("/tmp/ns-boot-lock")
        else:
            legacy_root = None
        already_exclusive = os.environ.get("NS_BOOT_ADMITTED") == "exclusive"
        if not already_exclusive:
            while legacy_root is not None and ns_boot_lock_blocks_exclusive():
                if time.monotonic() >= deadline:
                    raise TimeoutError(
                        "timed out waiting for ns-boot-lock.sh exclusive run to finish"
                    )
                time.sleep(min(0.25, max(0.01, deadline - time.monotonic())))
            remaining = max(0.0, deadline - time.monotonic())
            pool = ns_flock.FlockPool(
                self.root,
                mode="exclusive",
                cap=1,
                owner_pid=self.owner_pid,
                purpose=f"HostExclusiveLease ({self.evidence['mode']})",
                legacy_boot_root=legacy_root,
            )
            if not pool.acquire(wait_s=remaining, poll_s=0.25):
                pool.release()
                raise TimeoutError("timed out waiting for the unified exclusive boot lock")
            self._flock_pool = pool
        try:
            # #3021-hardened access to holders/ even when inheriting NS_BOOT_ADMITTED=exclusive.
            if self._flock_pool is not None:
                hfd = self._flock_pool.holders_fd
            else:
                self._root_fd = ns_flock.open_trusted_root(self.root, create=True, shared_sticky=True)
                self._holders_fd = ns_flock.open_sub_dir(
                    self._root_fd, "holders", create=True, shared_sticky=True
                )
                hfd = self._holders_fd
            # Guard nested same-PID HostExclusiveLease from clobbering outer owner's token.
            outer_same_pid = (
                already_exclusive
                and os.environ.get("NS_HOST_EXCLUSIVE_TOKEN", "").startswith(f"{self.owner_pid}-")
                and os.environ.get("NS_HOST_EXCLUSIVE_ROOT", "") == str(self.root)
            )
            holders_dir = self.root / "holders"
            if outer_same_pid:
                self._owns_token_files = False
                self._token_name = None
                self._evidence_name = None
                self.evidence_path = Path(
                    os.environ.get(
                        "NS_HOST_EXCLUSIVE_EVIDENCE",
                        str(holders_dir / f"{self.owner_pid}.evidence.json"),
                    )
                )
            else:
                self._holders_fd = hfd if self._flock_pool is None else self._flock_pool.holders_fd
                self._token_name = f"{self.owner_pid}.token"
                self._evidence_name = f"{self.owner_pid}.evidence.json"
                self._owns_token_files = True
                ns_flock.write_atomic_entry(hfd, self._token_name, f"{self.token}\n", mode=0o644)
                self._token_path = holders_dir / self._token_name
                self.evidence_path = holders_dir / self._evidence_name
                self.evidence["acquired_at"] = dt.datetime.now(dt.timezone.utc).isoformat()
                self.evidence["thermal_before"] = _thermal_snapshot()
                self._write_evidence()
            for name, value in {
                "NS_BOOT_ADMITTED": "exclusive",
                "NS_HOST_EXCLUSIVE_ROOT": str(self.root),
                "NS_HOST_EXCLUSIVE_TOKEN": (
                    os.environ["NS_HOST_EXCLUSIVE_TOKEN"] if outer_same_pid else self.token
                ),
                "NS_HOST_EXCLUSIVE_EVIDENCE": str(self.evidence_path),
            }.items():
                self._previous_env[name] = os.environ.get(name)
                os.environ[name] = value
            if self.admit_busy:
                self.evidence["admitted_at"] = dt.datetime.now(dt.timezone.utc).isoformat()
                if self._owns_token_files:
                    self._write_evidence()
            else:
                self._wait_for_idle(deadline)
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise
        self._monitor = threading.Thread(target=self._monitor_host, daemon=True)
        self._monitor.start()
        return self

    def __exit__(self, _exc_type, _exc, _tb) -> None:
        self._stop.set()
        if self._monitor is not None:
            self._monitor.join(timeout=2.0)
        self.evidence["released_at"] = dt.datetime.now(dt.timezone.utc).isoformat()
        self.evidence["thermal_after"] = _thermal_snapshot()
        for name, previous in self._previous_env.items():
            if previous is None:
                os.environ.pop(name, None)
            else:
                os.environ[name] = previous
        if self._owns_token_files and self._holders_fd is not None:
            for entry in (self._token_name, self._evidence_name):
                if entry is not None:
                    try:
                        os.unlink(entry, dir_fd=self._holders_fd)
                    except OSError:
                        pass
            self._owns_token_files = False
            self._token_path = None
        if self._flock_pool is not None:
            self._holders_fd = None
            self._flock_pool.release()
            self._flock_pool = None
        else:
            for attr in ("_holders_fd", "_root_fd"):
                fd = getattr(self, attr, None)
                if fd is not None and fd >= 0:
                    try:
                        os.close(fd)
                    except OSError:
                        pass
                setattr(self, attr, None)


class OutputReader:
    def __init__(self, proc: subprocess.Popen[str]):
        self.proc = proc
        self.lines: list[str] = []
        self.queue: queue.Queue[str] = queue.Queue()
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self) -> None:
        assert self.proc.stdout is not None
        for line in self.proc.stdout:
            self.lines.append(line)
            self.queue.put(line)
            print(line, end="", flush=True)

    def text(self) -> str:
        return "".join(self.lines)


def wait_for_launch(
    reader: OutputReader, proc: subprocess.Popen[str], timeout: float,
) -> Path | None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            line = reader.queue.get(timeout=0.2)
        except queue.Empty:
            if proc.poll() is not None:
                return None
            continue
        path = newworld.launch_log_from_line(line)
        if path is not None:
            return path
    return None


@dataclass(frozen=True)
class LifecycleLeaseIdentity:
    """One immutable claim from the slot controller about this lifecycle run."""

    lease_path: Path
    run_dir: Path
    rundir_text: str
    wrapper_pid: int
    emulator_pid: int
    start: int
    label: str
    binary: Path

    def snapshot(self) -> tuple[str, int, int, int, str, str]:
        return (
            self.rundir_text,
            self.wrapper_pid,
            self.emulator_pid,
            self.start,
            self.label,
            str(self.binary),
        )

    def to_dict(self) -> dict[str, object]:
        return {
            "lease": str(self.lease_path),
            "rundir": self.rundir_text,
            "wrapper_pid": self.wrapper_pid,
            "emu_pid": self.emulator_pid,
            "start": self.start,
            "label": self.label,
            "binary": str(self.binary),
        }


class LifecycleLeaseError(RuntimeError):
    """A harness refusal: no score or guest-visible action is permitted."""


class LifecycleLeaseNotPublished(LifecycleLeaseError):
    """This invocation's slot lease never appeared (#2326)."""


class LifecycleLeaseExited(LifecycleLeaseError):
    """The pinned lease's own wrapper or emulator is not (fully) running."""


class WorkloadShutdownFailed(LifecycleLeaseExited):
    """The completed slot lease and wrapper agree on a nonzero workload exit."""

    def __init__(self, outcome: dict[str, object]):
        super().__init__(f"workload shutdown returned {outcome['exit']}")
        self.outcome = outcome


def _lease_number(lease: dict[str, str], name: str) -> int:
    value = lease.get(name, "")
    if not value.isdigit() or int(value) <= 1:
        raise LifecycleLeaseError(f"slot lease has no valid {name}")
    return int(value)


def _is_lease_exiting(process: dict[str, object]) -> bool:
    """macOS ps ``Z`` or an ``E`` modifier: no longer safe for live actions."""
    state = str(process.get("stat", ""))
    return state.startswith("Z") or (
        len(state) > 1 and state[0] in "IRSTU?" and "E" in state[1:]
    )


def _is_exiting_comm(process: dict[str, object], binary: Path) -> bool:
    """macOS kernel parenthesizes exiting process comm as ``(<basename>)`` before Z/reap."""
    return str(process.get("command", "")).strip() == f"({binary.name})"


def _lease_binary_matches(process: dict[str, object], binary: Path) -> bool:
    command = str(process.get("command", "")).strip()
    if not command:
        return False
    resolved = binary.resolve()
    candidates = {str(resolved)}
    if binary.is_absolute():
        candidates.add(str(binary))
    for prefix in candidates:
        if command == prefix or (
            command.startswith(prefix) and command[len(prefix)].isspace()
        ):
            return True
    try:
        if Path(command).resolve() == resolved:
            return True
    except (OSError, RuntimeError):
        pass
    try:
        parts = shlex.split(command)
        executable = Path(parts[0]).resolve() if parts else None
    except ValueError:
        executable = None
    return executable == resolved


def _lease_path_is_regular_slot_file(lease_path: Path) -> bool:
    """Require the authoritative lease leaf before opening its contents."""
    slot_dir = lease_path.parent
    if lease_path.name != "lease" or not re.fullmatch(r"slot[0-9]+", slot_dir.name):
        return False
    try:
        return not lease_path.is_symlink() and lease_path.is_file() and slot_dir.is_dir()
    except OSError:
        return False


def _lease_rundir_is_this_slot(lease_path: Path, run_dir: Path) -> bool:
    """Admit one existing ``slotN/runs/<run>`` directory for ``lease_path``."""
    slot_dir = lease_path.parent
    runs_dir = run_dir.parent
    if (
        not _lease_path_is_regular_slot_file(lease_path)
        or not run_dir.is_absolute()
        or run_dir.name in {"", ".", ".."}
        or runs_dir.name != "runs"
        or ".." in run_dir.parts
    ):
        return False
    try:
        return (
            runs_dir.is_dir()
            and not run_dir.is_symlink()
            and run_dir.is_dir()
            and (slot_dir / "runs").is_dir()
            and runs_dir.samefile(slot_dir / "runs")
            and run_dir.parents[1].samefile(slot_dir)
        )
    except OSError:
        return False


def lifecycle_lease_identity(
    lease_path: Path,
    *,
    invocation_pid: int,
    invocation_start: int,
    expected_binary: Path,
    expected_label: str,
    processes: dict[int, dict[str, object]],
    require_live: bool = True,
) -> LifecycleLeaseIdentity:
    """Validate one authoritative lease against this invocation's process tree."""
    if not _lease_path_is_regular_slot_file(lease_path):
        raise LifecycleLeaseError("slot lease is not this slot's regular lease file")
    lease = newworld.key_value_file(lease_path)
    wrapper_pid = _lease_number(lease, "wrapper_pid")
    emulator_pid = _lease_number(lease, "emu_pid")
    start = _lease_number(lease, "start")
    rundir_text = lease.get("rundir", "")
    if not rundir_text:
        raise LifecycleLeaseError("slot lease omitted rundir")
    run_dir = Path(rundir_text)
    if not _lease_rundir_is_this_slot(lease_path, run_dir):
        raise LifecycleLeaseError("slot lease rundir is not this slot's exact run directory")
    if start < invocation_start:
        raise LifecycleLeaseError("slot lease predates this lifecycle invocation")
    if lease.get("label") != expected_label:
        raise LifecycleLeaseError("slot lease label differs from this lifecycle invocation")
    recorded_binary = lease.get("binary", "")
    if not recorded_binary or Path(recorded_binary).resolve() != expected_binary.resolve():
        raise LifecycleLeaseError("slot lease binary differs from the preflight-resolved binary")
    wrapper = processes.get(wrapper_pid)
    emulator = processes.get(emulator_pid)
    if (
        wrapper is not None
        and _is_lease_exiting(wrapper)
        and not str(wrapper.get("stat", "")).startswith("Z")
    ):
        if not _is_descendant(wrapper_pid, invocation_pid, processes):
            raise LifecycleLeaseError("slot lease exiting wrapper left its pinned process tree")
    emulator_exiting = emulator is not None and (
        _is_lease_exiting(emulator) or _is_exiting_comm(emulator, expected_binary)
    )
    if (
        emulator_exiting
        and not str(emulator.get("stat", "")).startswith("Z")
    ):
        if wrapper is None or not _is_descendant(emulator_pid, wrapper_pid, processes):
            raise LifecycleLeaseError("slot lease exiting emulator left its pinned process tree")
    if wrapper is not None and _is_lease_exiting(wrapper):
        wrapper = None
    if emulator_exiting:
        emulator = None
    if wrapper is None or emulator is None:
        if require_live or wrapper is not None or emulator is not None:
            raise LifecycleLeaseExited("slot lease names an exited wrapper or emulator")
    else:
        if not _is_descendant(wrapper_pid, invocation_pid, processes):
            raise LifecycleLeaseError("slot lease wrapper is not a descendant of this invocation")
        if not _is_descendant(emulator_pid, wrapper_pid, processes):
            raise LifecycleLeaseError("slot lease emulator is not a child of its wrapper")
        if not _lease_binary_matches(emulator, expected_binary):
            raise LifecycleLeaseError(
                "slot lease emulator command differs from the expected binary"
            )
        if require_live and (
            not HostExclusiveLease._pid_alive(wrapper_pid)
            or not HostExclusiveLease._pid_alive(emulator_pid)
        ):
            raise LifecycleLeaseExited("slot lease names an exited wrapper or emulator")
    return LifecycleLeaseIdentity(
        lease_path=lease_path,
        run_dir=run_dir,
        rundir_text=rundir_text,
        wrapper_pid=wrapper_pid,
        emulator_pid=emulator_pid,
        start=start,
        label=expected_label,
        binary=expected_binary.resolve(),
    )


def wait_for_lifecycle_lease(
    proc: subprocess.Popen[str],
    *,
    invocation_start: int,
    expected_binary: Path,
    expected_label: str,
    timeout: float,
    slots_root: Path | None = None,
) -> LifecycleLeaseIdentity:
    """Wait for the one slot-controller lease owned by `proc`, never stdout."""
    root = (slots_root or Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots"))).resolve()
    started = time.monotonic()
    deadline = started + timeout
    wrapper_bound = float(os.environ.get("NS_HOST_EXCLUSIVE_WAIT_SECONDS", "") or 1800)
    drain_bound = started + timeout + wrapper_bound + min(30.0, wrapper_bound)
    draining = False
    last_error = "slot controller did not publish a lease for this invocation"
    while True:
        processes = _host_processes()
        leases = sorted(root.glob("slot*/lease"))
        for lease_path in leases:
            try:
                return lifecycle_lease_identity(
                    lease_path,
                    invocation_pid=proc.pid,
                    invocation_start=invocation_start,
                    expected_binary=expected_binary,
                    expected_label=expected_label,
                    processes=processes,
                )
            except LifecycleLeaseError as exc:
                last_error = str(exc)
        if proc.poll() is not None:
            break
        now = time.monotonic()
        if now >= deadline:
            if now < drain_bound and _own_wrapper_holds_host_lease(proc.pid, processes):
                draining = True
                time.sleep(1.0)
                continue
            break
        time.sleep(0.02)
    elapsed = time.monotonic() - started
    if draining:
        raise LifecycleLeaseNotPublished(
            f"no slot lease from this invocation after {elapsed:.0f} s: its wrapper still held "
            f"the host-exclusive lease waiting for other emulators (last other-slot refusal: "
            f"{last_error})"
        )
    raise LifecycleLeaseNotPublished(
        f"no slot lease from this invocation within {elapsed:.0f} s "
        f"(last other-slot refusal: {last_error})"
    )


def _own_wrapper_holds_host_lease(
    relay_pid: int, processes: dict[int, dict[str, object]],
) -> bool:
    """True when a descendant of our relay holds an exclusive boot flock (#2326, #39)."""
    root = ns_flock.boot_flock_root(default=HOST_EXCLUSIVE_ROOT)
    holders = root / "holders"
    try:
        entries = list(holders.iterdir())
    except OSError:
        return False
    for entry in entries:
        if not entry.name.isdigit():
            continue
        owner = int(entry.name)
        if owner != relay_pid and _is_descendant(owner, relay_pid, processes):
            return True
    return False


def revalidate_lifecycle_lease(
    identity: LifecycleLeaseIdentity,
    *,
    invocation_pid: int,
    invocation_start: int,
    expected_binary: Path,
    expected_label: str,
    require_live: bool = True,
) -> None:
    """Refuse rollover or PID reuse; never adopt the replacement lease."""
    current = lifecycle_lease_identity(
        identity.lease_path,
        invocation_pid=invocation_pid,
        invocation_start=invocation_start,
        expected_binary=expected_binary,
        expected_label=expected_label,
        processes=_host_processes(),
        require_live=require_live,
    )
    if current.snapshot() != identity.snapshot():
        raise LifecycleLeaseError("slot lease rolled over or changed during this lifecycle run")


def _matching_receipt_lease(text: str, identity: LifecycleLeaseIdentity) -> dict[str, str] | None:
    expected = identity.to_dict()
    del expected["lease"]
    fields: dict[str, str] = {}
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep and (key in expected or key in ("end", "exit_status")):
            if key in fields:
                return None
            fields[key] = value
    binary = fields.get("binary", "")
    if not binary or Path(binary).resolve() != identity.binary:
        return None
    if any(fields.get(key) != str(value) for key, value in expected.items() if key != "binary"):
        return None
    return fields


def _completed_snapshot_matches(text: str, identity: LifecycleLeaseIdentity) -> bool:
    fields = _matching_receipt_lease(text, identity)
    if fields is None:
        return False
    end = fields.get("end", "")
    status = fields.get("exit_status", "")
    return (
        end.isascii() and end.isdigit() and int(end) >= identity.start
        and (LEASE_EXIT_STATUS_RE.fullmatch(status) is not None
             or status in ("interrupted", "wrapper-error"))
    )


def _read_regular_run_file(run_fd: int, name: str) -> str:
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(name, flags, dir_fd=run_fd), encoding="utf-8", errors="replace") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise LifecycleLeaseError(f"{name} is not a regular run file")
        return stream.read()


def _read_completed_boot_log(identity: LifecycleLeaseIdentity) -> str:
    """Read from the pinned run directory after the wrapper's #2339 snapshot."""
    run_dir = identity.run_dir
    if run_dir.parent.resolve(strict=True) != identity.lease_path.parent.resolve(strict=True) / "runs":
        raise LifecycleLeaseError("completed run is outside the pinned slot's runs directory")
    # Open both files relative to the same directory descriptor. Neither a
    # convenience symlink nor the successor's mutable lease can select the log.
    run_fd = os.open(run_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        snapshot = _read_regular_run_file(run_fd, "lease.snapshot")
        if not _completed_snapshot_matches(snapshot, identity):
            raise LifecycleLeaseError("completed snapshot does not match the pinned lease")
        log = _read_regular_run_file(run_fd, "boot.log")
        if (snapshot != _read_regular_run_file(run_fd, "lease.snapshot")
                or not os.path.samestat(os.fstat(run_fd), run_dir.stat(follow_symlinks=False))):
            raise LifecycleLeaseError("completed run changed during the boot log read")
        return log
    finally:
        os.close(run_fd)


@dataclass
class LifecycleLeaseGuard:
    """Make lease revalidation inseparable from lifecycle reads and actions."""

    identity: LifecycleLeaseIdentity
    invocation_pid: int
    invocation_start: int
    expected_binary: Path
    expected_label: str

    def verify(self, *, require_live: bool = True) -> None:
        revalidate_lifecycle_lease(
            self.identity,
            invocation_pid=self.invocation_pid,
            invocation_start=self.invocation_start,
            expected_binary=self.expected_binary,
            expected_label=self.expected_label,
            require_live=require_live,
        )

    def read_text(self, path: Path, *, require_live: bool = True) -> str:
        self.verify(require_live=require_live)
        text = path.read_text(errors="replace") if path.exists() else ""
        self.verify(require_live=require_live)
        return text

    def action_with_log(self, path: Path, callback):
        return self.action(lambda: callback(path.read_text(errors="replace")))

    def action(self, callback, *, allow_clean_exit: bool = False):
        self.verify()
        result = callback()
        self.verify(require_live=not allow_clean_exit)
        return result

    def terminate_relay(self, proc: subprocess.Popen[str], reader: OutputReader) -> None:
        self.verify()
        proc.terminate()
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            self.verify()
            proc.kill()
            proc.wait(timeout=5)
        reader.thread.join(timeout=2.0)


def _kill_process_group(pgid: int, sig: int) -> None:
    if pgid <= 0:
        return
    try:
        os.killpg(pgid, sig)
    except (ProcessLookupError, PermissionError, OSError):
        pass


def stop_unbound_relay(
    proc: subprocess.Popen[str], reader: "OutputReader | None", timeout: float = 15.0,
) -> str:
    """Stop OUR OWN relay when no lifecycle lease was ever bound; return what happened."""
    if proc.poll() is not None:
        return f"relay had already exited (rc={proc.returncode})"
    proc.terminate()
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        return (
            f"terminated own unbound relay pid {proc.pid}, "
            f"but it is still running after {timeout:.0f}s"
        )
    if reader is not None:
        reader.thread.join(timeout=2.0)
    return f"terminated own unbound relay pid {proc.pid} (rc={proc.returncode})"


def final_artifact_refusal(
    guard: LifecycleLeaseGuard | None, collector,
) -> tuple[str, str, int] | None:
    """Run final artifact collection or return its typed non-scored refusal."""
    try:
        if guard is not None:
            guard.verify(require_live=False)
        collector()
    except LifecycleLeaseError as exc:
        return ("INCONCLUSIVE", f"lifecycle lease refusal during final artifacts: {exc}", 4)
    return None


def wait_for_text(
    path: Path,
    marker: str,
    timeout: float,
    proc: subprocess.Popen[str],
    guard: LifecycleLeaseGuard | None = None,
    *,
    read_log: Callable[[], str] | None = None,
    expected_count: int = 1,
) -> tuple[str, float | None]:
    def read(*, require_live: bool = True) -> str:
        if guard is not None:
            return guard.read_text(path, require_live=require_live)
        if read_log is not None:
            return read_log()
        return path.read_text(errors="replace") if path.exists() else ""

    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return read(require_live=False), None
        text = read()
        if expected_count <= 1:
            if marker in text:
                return text, time.monotonic()
        else:
            if text.count(marker) >= expected_count:
                return text, time.monotonic()
        time.sleep(0.2)
    return read(require_live=proc.poll() is None), None


def wait_for_emulator_pid(
    lease_path: Path, proc: subprocess.Popen[str], timeout: float = 5.0,
) -> int | None:
    """Wait for the wrapper's second-stage launch to publish its owned PID."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        lease = newworld.key_value_file(lease_path)
        pid_text = lease.get("emu_pid")
        if pid_text and pid_text.isdigit():
            return int(pid_text)
        if proc.poll() is not None:
            return None
        time.sleep(0.02)
    return None


def wait_for_socket(
    port: int, timeout: float, guard: LifecycleLeaseGuard | None = None,
) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            def connect() -> bool:
                with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                    return True
            return guard.action(connect) if guard is not None else connect()
        except OSError:
            time.sleep(0.2)
    return False


def _ancestor_pids() -> set[int]:
    ancestors = {os.getpid()}
    pid = os.getppid()
    while pid > 1 and pid not in ancestors:
        ancestors.add(pid)
        try:
            parent = subprocess.run(
                ["ps", "-o", "ppid=", "-p", str(pid)],
                capture_output=True, text=True, errors="replace", timeout=30,
            )
        except subprocess.TimeoutExpired:
            break
        if parent.returncode != 0 or not parent.stdout.strip().isdigit():
            break
        pid = int(parent.stdout.strip())
    return ancestors


def _shared_boot_admission(*, allow_exclusive: bool = False) -> dict[str, object]:
    """Bind outcome-only use to an ancestor's live boot admission.

    Admitted means BOTH: NS_BOOT_ADMITTED names the mode (set by ns_flock.py `run`
    --admit-env, which ns-boot-lock.sh and ns-host-lease use), AND a strict
    ancestor holds that mode right now in the boot flock pool, read through
    ns_flock's own primitives (#62).  Before #62 this read a pre-#42
    `/tmp/ns-boot-shared/token*/owner` layout that no wrapper writes any more,
    so every wrapper was refused.  The env marker alone is forgeable, so it
    never suffices.  When the marker is absent (an `ns_flock.py run` without
    --admit-env, or a stripped environment) the live ancestor holder's own
    mode is used, the same rule ns_flock's `run` pass-through applies (#3696).
    Exclusive admission does not satisfy a shared-only (VM-on) lane: that arm's
    refusal is unchanged.
    """
    root = ns_flock.boot_flock_root(default=HOST_EXCLUSIVE_ROOT)
    holders = ns_flock.live_ancestor_holders(
        root, lambda: _ancestor_pids() - {os.getpid()})
    admitted = os.environ.get("NS_BOOT_ADMITTED", "")
    if not admitted:
        held = {record.get("mode") for _pid, record in holders}
        admitted = "shared" if "shared" in held else "exclusive" if "exclusive" in held else ""
    if admitted in ("shared", "1"):
        mode = "shared"
    elif allow_exclusive and admitted == "exclusive":
        mode = "exclusive"
    else:
        lane = "app" if allow_exclusive else "VM-on shared"
        raise BootAdmissionError(f"{lane} boot requires outer ns-boot-lock.sh admission")

    for pid, record in holders:
        if record.get("mode") == mode:
            return {
                "mode": mode,
                "token": str(root / "holders" / str(pid)),
                "owner_pid": pid,
                "purpose": record.get("purpose", ""),
            }
    raise BootAdmissionError(
        f"boot lacks a live ancestor-owned {mode} admission "
        f"(no kernel-flocked {mode} holder of an ancestor in {root}/holders)")


shared_boot_admission = _shared_boot_admission


def launch_home(env: str) -> Path | None:
    """Extract the unique absolute ``HOME=...`` binding from a slot launch env string."""
    assignments = list(re.finditer(r"(?:^| )([A-Za-z_][A-Za-z0-9_]*)=", env))
    homes = [
        env[
            m.end():assignments[i + 1].start() if i + 1 < len(assignments) else len(env)
        ].strip()
        for i, m in enumerate(assignments)
        if m.group(1) == "HOME"
    ]
    if len(homes) != 1 or not Path(homes[0]).is_absolute():
        return None
    return Path(homes[0]).resolve()


_launch_home = launch_home


def vnc_port_from_log(boot_log: Path) -> int:
    for line in (boot_log.parent / "prefs").read_text(errors="replace").splitlines():
        if line.startswith("vncport "):
            return int(line.split()[1])
    raise RuntimeError("slot prefs name no VNC port")


def lease_emulator_pid_from_log(boot_log: Path) -> int | None:
    """This run's emulator PID, only when the slot lease's rundir= is this boot.log's dir."""
    lease = boot_log.parent.parent.parent / "lease"
    fields = newworld.key_value_file(lease) if lease.exists() else {}
    try:
        same = Path(fields.get("rundir", "")).resolve() == boot_log.parent.resolve()
    except OSError:
        same = False
    pid = fields.get("emu_pid", "")
    return int(pid) if same and "end" not in fields and pid.isdigit() else None


def slot_teardown_settle_s(env: dict[str, str] | None = None) -> float:
    """Bound on the wrapper's post-emulator teardown, mirroring ss-slot-boot.sh."""
    value = (os.environ if env is None else env).get("NS_SLOT_CRASH_REPORT_WAIT", "")
    crash_wait = (
        int(value)
        if re.fullmatch(r"[0-9]+", value)
        else DEFAULT_SLOT_CRASH_REPORT_WAIT_S
    )
    return float(crash_wait) + SLOT_TEARDOWN_MARGIN_S


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_revision() -> str:
    run = subprocess.run(
        ["git", "rev-parse", "HEAD"], cwd=REPO, capture_output=True, text=True,
    )
    value = run.stdout.strip()
    if run.returncode != 0 or not re.fullmatch(r"[0-9a-f]{40}", value):
        raise RuntimeError("could not resolve the benchmark repository revision")
    return value


def treatment_from_environment() -> tuple[str, str] | None:
    """Return the scheduled child treatment, rejecting ambiguous partial input."""
    name = os.environ.get("NS_E2E_TREATMENT_ENV", "")
    value = os.environ.get("NS_E2E_TREATMENT_VALUE", "")
    if not name and not value:
        return None
    if not ENV_NAME_RE.fullmatch(name):
        raise RuntimeError(f"invalid treatment environment name: {name!r}")
    if not value or any(char.isspace() for char in value):
        raise RuntimeError("treatment value must be non-empty and contain no whitespace")
    return name, value


def validate_launch_provenance(launch: dict[str, str]) -> tuple[Path, dict[str, str]]:
    """Bind a completed run to its actual binary and scheduled experiment arm."""
    binary_value = launch.get("binary", "")
    binary = Path(binary_value).expanduser().resolve() if binary_value else None
    if binary is None or not binary.is_file():
        raise RuntimeError("slot launch provenance omitted a valid emulator binary")
    binary_sha = file_sha256(binary)
    revision = git_revision()
    launch_revision = launch.get("git_head", "")
    if launch_revision != revision:
        raise RuntimeError("slot launch provenance did not match the repository revision")
    experiment_id = os.environ.get("NS_E2E_EXPERIMENT_ID", "")
    arm = os.environ.get("NS_E2E_ARM", "")
    treatment = treatment_from_environment()
    treatment_env, treatment_value = treatment or ("", "")
    expected_sha = os.environ.get("NS_E2E_EXPECTED_BINARY_SHA256", "")
    expected_revision = os.environ.get("NS_E2E_EXPECTED_GIT_REVISION", "")
    quiet_request = os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV, "")
    if quiet_request not in ("", "1"):
        raise RuntimeError("invalid internal heartbeat-quiet requirement")
    launch_env = launch.get("env", "").split()
    quiet_prefix = f"{HEARTBEAT_QUIET_ENV}="
    quiet_entries = [item for item in launch_env if item.startswith(quiet_prefix)]
    heartbeat_quiet = quiet_entries == [f"{HEARTBEAT_QUIET_ENV}=1"]
    if quiet_request == "1" and not heartbeat_quiet:
        raise RuntimeError("slot launch provenance omitted the exact heartbeat-quiet contract")
    if experiment_id:
        if arm not in ("A", "B") or treatment is None:
            raise RuntimeError("experiment child omitted its scheduled arm or treatment")
        treatment_prefix = f"{treatment_env}="
        if treatment_value == UNSET_TREATMENT_VALUE:
            if any(item.startswith(treatment_prefix) for item in launch_env):
                raise RuntimeError("slot launch provenance included the unset treatment")
        elif f"{treatment_env}={treatment_value}" not in launch_env:
            raise RuntimeError("slot launch provenance omitted the explicit treatment")
        if not expected_sha or binary_sha != expected_sha:
            raise RuntimeError("slot launch used a different emulator binary than scheduled")
        if not expected_revision or revision != expected_revision:
            raise RuntimeError("repository revision changed during the experiment")
    elif arm or treatment is not None or expected_sha or expected_revision:
        raise RuntimeError("partial experiment provenance is not allowed")
    metadata = {
        "experiment_id": experiment_id,
        "arm": arm,
        "treatment_env": treatment_env,
        "treatment_value": treatment_value,
        "binary_sha256": binary_sha,
        "git_revision": revision,
        "heartbeat_quiet": heartbeat_quiet,
    }
    return binary, metadata


def resolve_sheep_asset(name: str) -> Path:
    run = subprocess.run(
        [str(SHEEP), "resolve", name], cwd=REPO, capture_output=True, text=True,
    )
    value = run.stdout.strip()
    if run.returncode != 0 or not value:
        raise RuntimeError(f"required sheep asset did not resolve: {name}")
    path = Path(value).expanduser().resolve()
    if not path.is_file():
        raise RuntimeError(f"resolved sheep asset is absent: {path}")
    return path


def build_media(output: Path) -> tuple[Path, Path]:
    """Graft the writable Speedometer HFS onto the locked NewWorld boot APM."""
    boot = resolve_sheep_asset("disk-ata-921")
    bench_value = config.resolve_assets().disk
    if not Path(bench_value).is_file() and LEGACY_BENCH.is_file():
        bench_value = str(LEGACY_BENCH)
    bench = Path(bench_value).expanduser().resolve()
    if not bench.is_file():
        raise RuntimeError(f"Speedometer benchmark disk is absent: {bench}")
    run = subprocess.run(
        [
            str(APM_TOOL),
            "graft",
            "--disk",
            str(boot),
            "--hfs",
            str(bench),
            "--out",
            str(output),
            "--name",
            "Speedometer",
            "--reuse-free",
        ],
        cwd=REPO,
        capture_output=True,
        text=True,
    )
    if run.returncode != 0:
        detail = (run.stderr or run.stdout).strip()
        raise RuntimeError(f"failed to derive NewWorld Speedometer media: {detail}")
    return boot, bench


def clone_disk(
    source: Path,
    dest: Path,
    *,
    allow_full_copy: bool = True,
    headroom_bytes: int = FULL_COPY_HEADROOM,
) -> Path:
    """APFS clone (``cp -c``) ``source`` to ``dest`` so the source is never booted writable.

    Falls back to a bounded full copy when ``allow_full_copy=True`` (refusing
    if free space after the copy would drop below ``headroom_bytes``), or raises
    ``CloneRefused`` when ``allow_full_copy=False`` and ``cp -c`` fails.
    """
    source = Path(source)
    dest = Path(dest)
    if source.resolve() == dest.resolve():
        raise CloneRefused(f"refusing to clone disk onto itself: {dest}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    cp = subprocess.run(
        ["cp", "-c", str(source), str(dest)], capture_output=True, text=True,
    )
    if cp.returncode == 0:
        # Locked read-only master images (0444) preserve their mode under `cp -c`;
        # make the disposable clone owner-writable so the guest ATA drive can boot.
        mode = dest.stat().st_mode & 0o777
        if not (mode & 0o200):
            dest.chmod(mode | 0o200)
        return dest
    dest.unlink(missing_ok=True)
    if not allow_full_copy:
        detail = (cp.stderr or cp.stdout).strip()
        raise CloneRefused(f"could not clone disk {source.name}: {detail}")
    free = shutil.disk_usage(dest.parent).free
    need = source.stat().st_size + headroom_bytes
    if free < need:
        raise CloneRefused(
            f"no APFS clone possible and a full copy needs {need >> 30} GiB free "
            f"(image + {headroom_bytes >> 30} GiB) on {dest.parent}; {free >> 30} GiB free"
        )
    try:
        shutil.copyfile(source, dest)
    except BaseException:
        dest.unlink(missing_ok=True)
        raise
    return dest


def apply_su_schedule(
    mode: str,
    source: Path,
    media: Path,
    result: dict[str, Any],
    *,
    error_cls: type[Exception] = RuntimeError,
) -> dict[str, Any] | None:
    """Apply ``--guest-su-schedule`` (``off`` or ``as-installed``) on a private clone."""
    if mode not in SU_MODES:
        raise ValueError(f"unknown guest SU schedule mode {mode!r}; expected {SU_MODES}")
    result["guest_su_schedule"] = mode
    if mode != "off":
        result["su_schedule_edit"] = None
        return None
    try:
        edit = guest_software_update.apply_off(media, source=source)
    except guest_software_update.ScheduleError as exc:
        raise error_cls(f"cannot apply --guest-su-schedule off: {exc}") from None
    result["su_schedule_edit"] = edit
    return edit


def su_schedule_token(result: dict[str, Any]) -> str:
    """Format the ``su_schedule=...`` verdict token."""
    edit = result.get("su_schedule_edit") if result.get("guest_su_schedule") == "off" else None
    if result.get("guest_su_schedule") == "off" and edit is None:
        return "su_schedule=off-not-applied"
    return guest_software_update.summary_token(edit)


def su_tokens(result: dict[str, Any], *, include_guest_su: bool = True) -> str:
    """Format ``su_schedule=...`` (and ``guest_su=...`` when ``include_guest_su``)."""
    sched = su_schedule_token(result)
    if not include_guest_su:
        return sched
    seen = result.get("guest_su")
    report = (
        guest_software_update.Report(**{k: v for k, v in seen.items() if k != "signature"})
        if seen
        else None
    )
    return f"{sched} {report.token() if report else 'guest_su=unread'}"


# Host opt-in for unattended lanes: launch the guest with its native SDL window
# hidden (#3656). VNC, input mapping and capture are unchanged.
HIDE_WINDOW_ENV = "NS_E2E_HIDE_WINDOW"
GUEST_HIDE_WINDOW_ENV = "NS_SDL_HIDE_WINDOW"
CONSOLE_TRANSPORT_ENV = "NS_E2E_CONSOLE_TRANSPORT"
CONSOLE_TRANSPORTS = ("vnc", "shm", "rpc")


def resolve_console_transport(
    console_transport: str | None = None,
    environ: Mapping[str, str] | None = None,
) -> str:
    """Resolve console transport ('shm', 'rpc', or 'vnc'), defaulting to 'shm'."""
    if console_transport is not None:
        raw = str(console_transport).strip()
    else:
        source = os.environ if environ is None else environ
        raw = source.get(CONSOLE_TRANSPORT_ENV, "").strip()
    value = raw.lower() if raw else "shm"
    if value not in CONSOLE_TRANSPORTS:
        raise ValueError(
            f"unknown console_transport {raw!r}; expected one of {CONSOLE_TRANSPORTS}"
        )
    return value


def without_console_transport_request(
    environ: Mapping[str, str] | None = None,
) -> dict[str, str]:
    """Return ``environ`` without the consumed ``NS_E2E_CONSOLE_TRANSPORT`` request."""
    source = os.environ if environ is None else environ
    return {name: value for name, value in source.items() if name != CONSOLE_TRANSPORT_ENV}


def attach_console(
    rpc_client: Any,
    *,
    console_transport: str = "shm",
    session_id: int = 1,
    expected_peer_pid: int | None = None,
    timeout: float = 5.0,
    owns_rpc: bool = False,
    epoch: int = 0,
    rpc_console_factory: Callable[..., Any] | None = None,
) -> RpcConsole:
    """Construct an ``RpcConsole`` for ``shm``/``rpc`` transports."""
    transport = resolve_console_transport(console_transport)
    if transport == "vnc":
        raise ValueError("session.attach_console() requires 'shm' or 'rpc' console_transport")
    if rpc_console_factory is not None:
        console = rpc_console_factory(
            rpc_client,
            session_id=session_id,
            expected_peer_pid=expected_peer_pid,
            timeout=timeout,
        )
        set_epoch = getattr(console, "set_lifecycle_epoch", None)
        if callable(set_epoch):
            set_epoch(epoch)
        return console
    return RpcConsole(
        rpc_client,
        session_id=session_id,
        expected_peer_pid=expected_peer_pid,
        timeout=timeout,
        owns_rpc=owns_rpc,
        epoch=epoch,
    )


def attach_slot_console(
    runner: Any,
    *,
    timeout: float = 15.0,
    guarded: bool = True,
    wait_fn: Callable[[int], Any] | None = None,
    vnc_factory: Callable[..., Any] | None = None,
    guarded_factory: Callable[[Any, Any], Any] | None = None,
    missing_vnc_message: str | None = None,
) -> Any:
    """Attach the configured console for a ``SlotRunner`` (or mock runner in tests)."""
    if resolve_console_transport() == "vnc":
        port = runner.vnc_port()
        ok = port > 0 and (wait_fn(port) if wait_fn is not None else wait_for_port(port, timeout=timeout))
        if not ok:
            raise RuntimeError(missing_vnc_message or f"VNC port {port} did not accept connections")
        factory = Vnc if vnc_factory is None else vnc_factory
        if guarded_factory is None and guarded and hasattr(runner, "action"):
            client = runner.action(lambda: factory(port=port))
        else:
            client = factory(port=port)
        if not guarded:
            return client
        if guarded_factory is not None:
            return guarded_factory(runner, client)
        return runner.guarded_client(client)
    return runner.attach_console(timeout=timeout, guarded=guarded)


def _apply_console_transport_env(extra_env: dict[str, str], transport: str) -> None:
    if transport in ("shm", "rpc"):
        extra_env.setdefault("NS_CONSOLE_OWNER_PID", str(os.getpid()))
        extra_env.setdefault("NS_CONSOLE_MANAGED", "1")


def apply_console_transport_env(
    extra_env: dict[str, str],
    console_transport: str | None = None,
    environ: Mapping[str, str] | None = None,
) -> str:
    """Resolve and apply host console-ownership env vars when transport is shm/rpc."""
    transport = resolve_console_transport(console_transport, environ)
    _apply_console_transport_env(extra_env, transport)
    return transport


def open_console_for_log(
    boot_log: Path,
    *,
    timeout: float = 15.0,
    expected_peer_pid: int | None = None,
    legacy_port: int | None = None,
    console_transport: str | None = None,
    session_id: int = 1,
    epoch: int = 0,
    environ: Mapping[str, str] | None = None,
    rpc_console_factory: Callable[..., Any] | None = None,
    vnc_factory: Callable[..., Any] | None = None,
    wait_for_vnc: bool = True,
    port_waiter: Callable[[int, float], bool] | None = None,
) -> Any:
    """Attach the active console (``vnc`` or ``shm``/``rpc``) from a boot.log."""
    transport = resolve_console_transport(console_transport, environ)
    if transport == "vnc":
        port = legacy_port if legacy_port is not None else vnc_port_from_log(boot_log)
        waiter = wait_for_port if port_waiter is None else port_waiter
        if port <= 0 or (wait_for_vnc and not waiter(port, timeout=timeout)):
            raise RuntimeError(f"session VNC port {port} did not accept connections")
        factory = Vnc if vnc_factory is None else vnc_factory
        return factory(port=port)
    deadline = time.monotonic() + float(timeout)
    endpoint: Path | None = None
    while True:
        if boot_log.exists():
            endpoint = rpc.socket_path_from_log(
                boot_log.read_text(encoding="utf-8", errors="replace")
            )
            if endpoint is not None:
                break
        if time.monotonic() >= deadline:
            raise RuntimeError(f"C2.0 RPC endpoint missing in {boot_log}")
        time.sleep(0.1)
    remaining = max(0.5, deadline - time.monotonic())
    rpc_client = rpc.RpcClient.connect(endpoint, timeout=remaining)
    try:
        return attach_console(
            rpc_client,
            console_transport=transport,
            session_id=session_id,
            expected_peer_pid=expected_peer_pid,
            timeout=remaining,
            owns_rpc=True,
            epoch=epoch,
            rpc_console_factory=rpc_console_factory,
        )
    except Exception:
        try:
            rpc_client.close()
        except Exception:
            pass
        raise


def _callable_accepts_kwarg(fn: Any, name: str) -> bool:
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return False
    return any(
        param.kind == inspect.Parameter.VAR_KEYWORD or (
            param.name == name and param.kind in (
                inspect.Parameter.POSITIONAL_OR_KEYWORD,
                inspect.Parameter.KEYWORD_ONLY,
            )
        )
        for param in sig.parameters.values()
    )


def hide_window_overlay(*, measured: bool, owned: str | None,
                        environ: Mapping[str, str] | None = None) -> str | None:
    """Consume the host's NS_E2E_HIDE_WINDOW request; return the guest overlay to add.

    The one owner of the #3656/#3658 rule, shared by SlotRunner and the release-baseline
    lifecycle runners (#3672): only exact ``1`` requests a hidden window; a measured launch
    refuses it (hidden and visible timing rows are not comparable); a caller that already
    owns NS_SDL_HIDE_WINDOW must agree with it. Returns ``NS_SDL_HIDE_WINDOW=1`` when the
    overlay still has to be added, ``None`` when there is nothing to add. It does not
    establish that a window was actually hidden: the emulator's ``[WINDOW] intent`` receipt
    in boot.log is the in-band witness for that.
    """
    source = os.environ if environ is None else environ
    hide_request = source.get(HIDE_WINDOW_ENV, "")
    if hide_request not in ("", "1"):
        raise RuntimeError(f"{HIDE_WINDOW_ENV} must be 1 or unset")
    if hide_request != "1":
        return None
    # Opt-in only (#3656, maintainer decision): the default still shows the window. The
    # guest flag hides it without NS_SILICONSHEEP_CONSOLE, which would also switch the VNC
    # modifier profile and so the input arm.
    if measured:
        # A hidden window changes host presentation work; hidden and visible timing rows
        # are not comparable, so a measured launch stays visible.
        raise RuntimeError(f"{HIDE_WINDOW_ENV}=1 is not allowed on a measured launch")
    if owned is None:
        return f"{GUEST_HIDE_WINDOW_ENV}=1"
    if owned != "1":
        raise RuntimeError(f"{HIDE_WINDOW_ENV}=1 conflicts with caller "
                           f"{GUEST_HIDE_WINDOW_ENV}={owned}")
    return None


def without_hide_window_request(environ: Mapping[str, str] | None = None) -> dict[str, str]:
    """Return ``environ`` without the consumed NS_E2E_HIDE_WINDOW request (#3672).

    WHY (PK-14 parity): the release baseline (sheeplib.baseline.validate_release_environment)
    refuses every ambient NS_* control it does not allow-list, and it must stay that strict.
    NS_E2E_HIDE_WINDOW is a presentation-only request that the harness has already consumed
    -- translated by hide_window_overlay() into an explicit, recorded NS_SDL_HIDE_WINDOW=1
    overlay, or refused on a measured launch -- exactly as run_audio_922.py consumes
    NS_E2E_CENSUS_PROFILE before its child's baseline check. Leaving it ambient made every
    baseline lane (make e2e, e2e-audio-922, ...) refuse before booting whenever an agent
    followed the standing hide rule. Strip only after consuming: this is not a way to make
    the baseline ignore the request, and a measured launch still refuses it first.
    """
    source = os.environ if environ is None else environ
    return {name: value for name, value in source.items() if name != HIDE_WINDOW_ENV}


class SlotRunner:
    """Runner-compatible view of a slot-owned emulator and its live boot log."""

    def __init__(
        self,
        media: Path,
        dump_dir: Path,
        slot: int | None,
        profile: str = BENCHMARK_PROFILE,
        extra_env: dict[str, str] | None = None,
        emulator_args: tuple[str, ...] = (),
        timeout: int = 360,
        slot_exclusive: bool = True,
        native=None,
        *,
        functional_admission: bool = False,
        measured: bool = False,
        console_transport: str | None = None,
    ):
        self.native = native
        self.scored_log_files: ExitStack | None = None
        self._workload_exit_refusal: str | None = None
        self._bound_failed_exit: dict[str, object] | None = None
        self._score_refused = False
        self._scored_log: str | None = None
        self._scored_completion: tuple[dict[str, str], bool] | None = None
        self.measured = measured
        self.media = media
        self.dump_dir = dump_dir
        self.slot = slot
        self.profile = profile
        self.console_transport = resolve_console_transport(console_transport)
        self.extra_env = dict(extra_env or {})
        _apply_console_transport_env(self.extra_env, self.console_transport)
        self.emulator_args = tuple(emulator_args)
        if timeout <= 0:
            raise ValueError("slot timeout must be positive")
        if functional_admission:
            if slot_exclusive:
                raise ValueError("functional admission requires a nonexclusive slot launch")
            try:
                self.boot_admission = _shared_boot_admission(allow_exclusive=True)
            except BootAdmissionError as exc:
                raise LifecycleLeaseNotPublished(str(exc)) from exc
        elif not slot_exclusive and os.environ.get("NS_E2E_PHOTOSHOP_VMON") != "1":
            try:
                _shared_boot_admission()
            except RuntimeError as exc:
                raise ValueError(
                    "shared slot launch requires opt-in Photoshop VM-on arm or live boot admission"
                ) from exc
        self.timeout = timeout
        self.slot_exclusive = slot_exclusive
        self.proc: subprocess.Popen[str] | None = None
        self._pgid: int | None = None
        self.run_dir: Path | None = None
        self.guard: LifecycleLeaseGuard | None = None
        self.label = f"workload-{uuid.uuid4().hex}"
        self.settle_timeout = slot_teardown_settle_s()
        self._lines: list[str] = []
        self._thread: threading.Thread | None = None
        self._unbound_relay_cleanup: str | None = None
        self._unbound_cleanup_error: str | None = None

    def start(self) -> None:
        command = [
            str(SHEEP),
            "boot",
            "--profile",
            self.profile,
            "--label",
            self.label,
            "--timeout",
            str(self.timeout),
            "--env",
            f"NS_UI_DUMP_DIR={self.dump_dir}",
            "--env",
            f"NS_M18_ATA_IMAGE={self.media}",
            "--env",
            "NS_GUEST_CLOCK_TRACE=1",
            "--env",
            "NS_TIME_SCALE=1",
            "--",
            TEST_BOOT_ARG,
        ]
        if self.slot is not None:
            command.extend(["--slot", str(self.slot)])
        if self.slot_exclusive:
            command.append("--exclusive")
        emulator_args = (*self.emulator_args, *(self.native.trailing if self.native else ()))
        if emulator_args:
            command.extend(["--", *emulator_args])
        for overlay in (self.native.env if self.native else ()):
            split = command.index("--")
            command[split:split] = ["--env", overlay]
        treatment = treatment_from_environment()
        if treatment is not None:
            name, value = treatment
            if value != UNSET_TREATMENT_VALUE:
                split = command.index("--")
                command[split:split] = ["--env", f"{name}={value}"]
        quiet_request = os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV, "")
        if quiet_request not in ("", "1"):
            raise RuntimeError("invalid internal heartbeat-quiet requirement")
        if quiet_request == "1":
            if HEARTBEAT_QUIET_ENV in self.extra_env:
                raise RuntimeError("heartbeat-quiet overlay has two owners")
            split = command.index("--")
            command[split:split] = ["--env", f"{HEARTBEAT_QUIET_ENV}=1"]
        for name, value in self.extra_env.items():
            if not ENV_NAME_RE.fullmatch(name):
                raise RuntimeError(f"invalid extra environment name: {name!r}")
            if not value or any(char.isspace() for char in value):
                raise RuntimeError(
                    f"extra environment value for {name} must be non-empty and contain no whitespace"
                )
            split = command.index("--")
            command[split:split] = ["--env", f"{name}={value}"]
        vm_name = vm_policy.PIN_HYBRID_ASSIGNMENT.partition("=")[0]
        if (
            (self.measured or treatment is not None or quiet_request == "1")
            and vm_name not in self.extra_env
            and (treatment is None or treatment[0] != vm_name)
            and not vm_policy.profile_sets_vm(self.profile)
        ):
            split = command.index("--")
            command[split:split] = ["--env", vm_policy.PIN_HYBRID_ASSIGNMENT]
        hide_overlay = hide_window_overlay(measured=self.measured,
                                           owned=self.extra_env.get(GUEST_HIDE_WINDOW_ENV))
        if hide_overlay is not None:
            split = command.index("--")
            command[split:split] = ["--env", hide_overlay]
        if os.environ.get("NS_E2E_PHASE_PROFILE") == "1":
            split = command.index("--")
            command[split:split] = ["--env", "NS_JIT_PROFILE=1"]
        if os.environ.get("NS_E2E_PHASE_LEDGER") == "1":
            split = command.index("--")
            command[split:split] = ["--env", "NS_JIT_PHASE_LEDGER=1"]
        if os.environ.get("NS_E2E_CHAIN_OWNER_PROFILE") == "1":
            split = command.index("--")
            command[split:split] = ["--env", "NS_JIT_CHAIN_OWNER_PROFILE=1"]
        # The request was consumed above; the emulator child sees only the overlay (#3672).
        process_env = {**without_hide_window_request(), "PYTHONUNBUFFERED": "1",
                       "NS_SLOT_NO_CDROM": "1"}
        expected_binary = Path(process_env.get("NS_SLOT_BINARY") or EMULATOR).expanduser().resolve()
        if treatment is not None and treatment[1] == UNSET_TREATMENT_VALUE:
            process_env.pop(treatment[0], None)
        invocation_start = int(time.time())
        self.proc = subprocess.Popen(
            command,
            cwd=REPO,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            pass_fds=self.native.pass_fds if self.native else (),
            env=process_env,
            start_new_session=True,
        )
        pid = getattr(self.proc, "pid", None)
        self._pgid = (
            pid
            if isinstance(self.proc, _REAL_POPEN) and isinstance(pid, int) and pid > 0
            else None
        )
        self._thread = threading.Thread(target=self._drain, daemon=True)
        self._thread.start()
        try:
            identity = wait_for_lifecycle_lease(
                self.proc,
                invocation_start=invocation_start,
                expected_binary=expected_binary,
                expected_label=self.label,
                timeout=25.0,
            )
            self.guard = LifecycleLeaseGuard(
                identity, self.proc.pid, invocation_start, expected_binary, self.label
            )
            self.run_dir = identity.run_dir
            if self.scored_log_files is not None:
                self._bind_scored_log(self.scored_log_files)
            self.dump_dir.mkdir(parents=True, exist_ok=True)
            (self.dump_dir / "slot-identity.json").write_text(
                json.dumps(
                    {
                        "lease": str(identity.lease_path),
                        "rundir": identity.rundir_text,
                        "wrapper_pid": identity.wrapper_pid,
                        "emu_pid": identity.emulator_pid,
                        "start": identity.start,
                        "label": identity.label,
                        "binary": str(identity.binary),
                        "invocation_pid": self.proc.pid,
                        "invocation_start": invocation_start,
                    },
                    indent=2,
                )
                + "\n"
            )
        except BaseException as exc:
            refusal: str | None = None
            if isinstance(exc, LifecycleLeaseNotPublished) and self.proc.poll() not in (None, 0):
                if self._thread is not None:
                    self._thread.join(timeout=2.0)
                if self._thread is None or not self._thread.is_alive():
                    refusal = next(
                        (
                            line.strip()
                            for line in reversed(self._lines)
                            if line.startswith("ss-slot-boot: ERROR: ")
                        ),
                        None,
                    )
            if self.proc.poll() is None:
                # Never leave an unbound relay or half-started slot running if lease
                # discovery or slot-identity persistence fails. Preserve the no-SIGKILL
                # rule on unbound relays via stop_unbound_relay(), and cache the result
                # so stop_for_cleanup() reports it without signalling the relay twice.
                if self.guard is not None:
                    try:
                        self.terminate()
                    except Exception as cleanup_exc:
                        self._unbound_cleanup_error = str(cleanup_exc)
                else:
                    try:
                        self._unbound_relay_cleanup = stop_unbound_relay(self.proc, None)
                    except (OSError, subprocess.TimeoutExpired) as cleanup_exc:
                        self._unbound_cleanup_error = str(cleanup_exc)
            if self._thread is not None and self.proc.poll() is not None:
                self._thread.join(timeout=2.0)
            if refusal:
                raise LifecycleLeaseNotPublished(refusal) from exc
            raise

    def _drain(self) -> None:
        assert self.proc is not None and self.proc.stdout is not None
        for line in self.proc.stdout:
            self._lines.append(line)
            print(line, end="", flush=True)

    @property
    def boot_log(self) -> Path:
        if self.run_dir is None:
            raise RuntimeError("slot run has no boot log")
        self._owned_read(lambda live: self.verify(require_live=live))
        return self.run_dir / "boot.log"

    def _owned_read(self, operation):
        live = self.is_running()
        try:
            return operation(live)
        except LifecycleLeaseExited:
            if not live:
                raise
        self._settle_after_guest_exit()
        return operation(False)

    def _settle_after_guest_exit(self) -> None:
        assert self.proc is not None
        try:
            self.proc.wait(timeout=self.settle_timeout)
        except subprocess.TimeoutExpired:
            raise LifecycleLeaseError(
                f"slot wrapper did not exit within {self.settle_timeout:.0f}s after its "
                "emulator exited; a half-live lease is never read"
            ) from None
        if self._thread is not None:
            self._thread.join(timeout=2.0)

    def verify(self, *, require_live: bool = True) -> None:
        if self.guard is None:
            raise LifecycleLeaseError("slot run has no bound lease")
        self.guard.verify(require_live=require_live)

    def action(self, callback):
        self.verify()
        assert self.guard is not None
        return self.guard.action(callback)

    def guarded_client(self, client):
        return LeaseBoundClient(self, client)

    def action_with_log(self, callback):
        if self.guard is None or self.run_dir is None:
            raise LifecycleLeaseError("slot run has no bound action log")
        if self.scored_log_files is not None:
            return self.guard.action(lambda: callback(self.log_text()))
        return self.guard.action_with_log(self.run_dir / "boot.log", callback)

    def read_run_file(self, name: str) -> str:
        if self.guard is None:
            raise LifecycleLeaseError("slot run has no bound lease")
        assert self.run_dir is not None
        guard, path = self.guard, self.run_dir / name
        if name == "boot.log" and self.scored_log_files is not None:
            if self._score_refused:
                raise LifecycleLeaseError("refusing a rejected scored boot log")
            if self._scored_log is not None:
                self.verify_scored_boot_log()
                return self._scored_log

            def read_pinned(live):
                guard.verify(require_live=live)
                if not os.path.lexists(self.boot_log):
                    # An earlier guest failure may have no log. Its exit
                    # receipt still owns the verdict; missing text adds none.
                    guard.verify(require_live=live)
                    return ""
                self._verify_log_path()
                text = self._read_pinned_boot_log()
                self._verify_log_path()
                guard.verify(require_live=live)
                return text

            return self._owned_read(read_pinned)
        return self._owned_read(lambda live: guard.read_text(path, require_live=live))

    def _bind_scored_log(self, stack: ExitStack) -> None:
        # Keep both inodes alive from lease discovery. A later unlink cannot
        # recycle the original inode number into a successor's regular file.
        self._score_refused = True
        try:
            self._score_read_lock = threading.Lock()
            self._score_dir_fd = os.open(self.run_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            stack.callback(os.close, self._score_dir_fd)
            named = os.stat("boot.log", dir_fd=self._score_dir_fd, follow_symlinks=False)
            if not stat.S_ISREG(named.st_mode) or named.st_nlink != 1:
                raise LifecycleLeaseError("boot.log is not a private regular file")
            fd = os.open("boot.log", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK,
                         dir_fd=self._score_dir_fd)
            self._score_stream = stack.enter_context(os.fdopen(fd, encoding="utf-8", errors="replace"))
            if not os.path.samestat(named, os.fstat(fd)):
                raise LifecycleLeaseError("boot.log changed during open")
        except OSError as exc:
            raise LifecycleLeaseError(f"boot.log binding refused: {exc}") from exc
        self._score_refused = False

    def _read_pinned_boot_log(self) -> str:
        # UI observers can take simultaneous snapshots of the same stream.
        with self._score_read_lock:
            self._score_stream.seek(0)
            return self._score_stream.read()

    def _verify_log_path(self) -> os.stat_result:
        try:
            directory = self.run_dir.stat(follow_symlinks=False)
            named = self.boot_log.stat(follow_symlinks=False)
            if (not os.path.samestat(directory, os.fstat(self._score_dir_fd))
                    or not os.path.samestat(named, os.fstat(self._score_stream.fileno()))
                    or named.st_nlink != 1):
                raise LifecycleLeaseError("boot log changed after binding")
            return named
        except (OSError, LifecycleLeaseError) as exc:
            self._score_refused = True
            raise LifecycleLeaseError(f"boot log ownership refused: {exc}") from exc

    def _verify_scored_log(self) -> None:
        """Check the stopped file and both directory and lease identities."""
        guard = self.guard
        if (guard is None or self.proc is None or self.proc.pid != guard.invocation_pid
                or self.proc.poll() is None or self.run_dir != guard.identity.run_dir):
            raise LifecycleLeaseError("scored boot log lacks a completed bound run")
        guard.verify(require_live=False)
        identity = guard.identity
        lease = identity.lease_path.read_text(errors="replace")
        fields = _matching_receipt_lease(lease, identity)
        if (fields is None or fields.get("exit_status") != "0"
                or not _completed_snapshot_matches(lease, identity)):
            raise LifecycleLeaseError("scored boot log lacks a matching completed lease")
        try:
            snapshot = _read_regular_run_file(self._score_dir_fd, "lease.snapshot")
        except FileNotFoundError:
            snapshot = None  # The wrapper retains this copy on a best-effort basis.
        if snapshot is not None and _matching_receipt_lease(snapshot, identity) != fields:
            raise LifecycleLeaseError("scored boot log has a foreign completed snapshot")
        completion = (fields, snapshot is not None)
        if self._scored_completion is not None and completion != self._scored_completion:
            raise LifecycleLeaseError("completed lease changed during scoring")
        self._scored_completion = completion
        if self._verify_log_path().st_ctime_ns != self._score_stat.st_ctime_ns:
            raise LifecycleLeaseError("scored boot log changed after binding")

    def verify_scored_boot_log(self) -> None:
        try:
            self._verify_scored_log()
        except (OSError, LifecycleLeaseError) as exc:
            self._score_refused = True
            raise LifecycleLeaseError(f"scored boot log ownership refused: {exc}") from exc

    def read_scored_boot_log(self) -> str:
        """Read only the open file bound at launch, after authenticating its completed lease."""
        if self._score_refused or self.scored_log_files is None:
            raise LifecycleLeaseError("scored boot log has no owned descriptor")
        self._score_refused = True
        self._score_stat = os.fstat(self._score_stream.fileno())
        self.verify_scored_boot_log()
        log = self._read_pinned_boot_log()
        self.verify_scored_boot_log()
        self._score_refused = False
        self._scored_log = log
        return log

    @contextmanager
    def scored_publication(self, artifacts: Path, result: dict):
        """Revalidate after serialization, immediately before the atomic rename."""
        with tempfile.TemporaryDirectory(dir=artifacts, prefix=".scored-result-") as tmp:
            stage = Path(tmp)
            yield stage
            try:
                self.verify_scored_boot_log()
            except LifecycleLeaseError:
                for key in ("vm", "verified", "bootLogReceipts"):
                    result.pop(key, None)
                raise
            (stage / "result.json").replace(artifacts / "result.json")

    def read_boot_log_for_receipts(self) -> str | None:
        """Read diagnostics from the pinned run, including its completed snapshot."""
        if self._score_refused or self._workload_exit_refusal is not None:
            return None
        if self._scored_log is not None or self._bound_failed_exit is not None:
            return self.log_text()
        guard = self.guard
        if guard is None or self.proc is None or self.proc.pid != guard.invocation_pid:
            return None
        live = self.proc.poll() is None
        identity = guard.identity
        try:
            try:
                guard.verify(require_live=live)
            except LifecycleLeaseExited:
                # The exit exception can precede the guard's identity comparison.
                # Wait only for our wrapper, while the lease still names this run.
                lease = identity.lease_path
                if (not live
                        or not _is_descendant(identity.wrapper_pid, guard.invocation_pid,
                                              _host_processes())
                        or not _lease_rundir_is_this_slot(lease, identity.run_dir)
                        or _matching_receipt_lease(lease.read_text(errors="replace"),
                                                   identity) is None):
                    raise
                self._settle_after_guest_exit()
                live = False
                guard.verify(require_live=False)
        except (LifecycleLeaseError, OSError):
            # The wrapper atomically retains its completed lease before unlock.
            # Recover only on a pre-read refusal. If the lease changes during a
            # guarded read, its post-read failure must still discard that read.
            return _read_completed_boot_log(identity)
        boot_log = identity.run_dir / "boot.log"
        if boot_log.is_symlink() or not boot_log.is_file():
            return None
        return guard.read_text(boot_log, require_live=live)

    def slot_outcome(self) -> dict[str, object] | None:
        if self.guard is None or self.proc is None or self.proc.poll() is None:
            return None
        if self._thread is not None:
            self._thread.join(timeout=2.0)
        identity = self.guard.identity
        lease_text = self.guard.read_text(identity.lease_path, require_live=False)
        match = next(
            (
                m
                for m in (
                    SLOT_EXIT_LINE_RE.match(line)
                    for line in reversed(self.wrapper_text().splitlines())
                )
                if m and m["rundir"] == identity.rundir_text
            ),
            None,
        )
        if match is None:
            return None
        exit_code, timed_out = int(match["exit"]), match["timed_out"] == "1"
        notes = [
            line.split("=", 1)[1]
            for line in lease_text.splitlines()
            if line.startswith("exit_status=")
        ]
        lease_note = notes[-1] if notes else None
        if lease_note is not None:
            recorded = LEASE_EXIT_STATUS_RE.match(lease_note)
            if (
                recorded is None
                or int(recorded["exit"]) != exit_code
                or bool(recorded["timed_out"]) != timed_out
            ):
                raise LifecycleLeaseError(
                    f"slot wrapper EXIT={exit_code} TIMED_OUT={int(timed_out)} disagrees "
                    f"with its lease exit_status={lease_note!r}"
                )
        return {
            "exit": exit_code,
            "timed_out": timed_out,
            "relay_exit": self.proc.poll(),
            "lease_exit_status": lease_note,
        }

    def guest_exit_outcome(self) -> dict[str, object]:
        if self.guard is None or self.proc is None:
            raise LifecycleLeaseError("slot run has no bound lease")
        if self.is_running():
            self._settle_after_guest_exit()
        self.verify(require_live=False)
        outcome = self.slot_outcome()
        if outcome is None:
            raise LifecycleLeaseError("guest exit has no slot EXIT= line naming this run")
        return outcome

    def report_log(self, result: dict[str, object], *, refresh: bool = False) -> str | None:
        # Only the independently authenticated exit retained by this runner
        # can survive a later diagnostic custody refusal.
        primary = getattr(self, "_bound_failed_exit", None)
        if primary is not None:
            result.update(verdict="FAIL", slot_outcome=primary)
        try:
            refusal = getattr(self, "_workload_exit_refusal", None)
            if refusal is not None:
                raise LifecycleLeaseError(refusal)
            log = self.log_text()
            outcome = primary if primary is not None else self.slot_outcome()
        except LifecycleLeaseError as exc:
            reason = f"lifecycle lease refusal during failure artifacts: {exc}"
            if refresh:
                result["artifact_refresh_refusal"] = reason
            elif primary is not None:
                result["artifact_log_refusal"] = reason
            else:
                record = classify_lease_refusal(self, exc)
                if record["verdict"] == "FAIL":
                    result["verdict"] = "FAIL"
                    result.setdefault("reason", record["reason"])
                    result["slot_outcome"] = record["slot_outcome"]
                else:
                    # Report callers map INCONCLUSIVE to exit 4. Only the
                    # classifier's pinned exit receipt can establish a crash.
                    result["verdict"] = "INCONCLUSIVE"
                    result["lease_refusal"] = reason
                    result.pop("slot_outcome", None)
                    if "guest_exit_refusal" in record:
                        result["guest_exit_refusal"] = record["guest_exit_refusal"]
            return None
        except Exception as exc:  # noqa: BLE001 -- the report path must not raise
            result["artifact_error"] = f"{type(exc).__name__}: {exc}"
            return None
        if outcome is not None:
            result["slot_outcome"] = outcome
        return log

    def launch_metadata(self) -> dict[str, str]:
        return dict(
            line.split("=", 1)
            for line in self.read_run_file("launch").splitlines()
            if "=" in line
        )

    def copy_artifacts(self, destination: Path) -> None:
        for name in ("boot.log", "launch", "prefs"):
            (destination / name).write_text(self.read_run_file(name))

    def log_text(self) -> str:
        if self._score_refused:
            raise LifecycleLeaseError("refusing a rejected scored boot log")
        if self.run_dir is None:
            return self.wrapper_text()
        return self.read_run_file("boot.log")

    def is_running(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def vnc_port(self) -> int:
        if self.run_dir is None:
            return 0
        value = next(
            (
                line.split(None, 1)[1]
                for line in self.read_run_file("prefs").splitlines()
                if len(line.split(None, 1)) == 2 and line.split(None, 1)[0] == "vncport"
            ),
            "",
        )
        return int(value) if value and value.isdigit() else 0

    def attach_console(
        self,
        timeout: float = 15.0,
        *,
        guarded: bool = True,
        legacy_port: int | None = None,
    ):
        """Attach the configured console backend (``vnc`` or ``shm``/``rpc``) for this slot."""
        if self.run_dir is None:
            raise LifecycleLeaseError("slot run has no bound run_dir")
        resolved_port = legacy_port
        if resolved_port is None and self.console_transport == "vnc":
            resolved_port = self.vnc_port()
        client = open_console_for_log(
            self.run_dir / "boot.log",
            timeout=timeout,
            expected_peer_pid=self._emulator_pid(),
            legacy_port=resolved_port,
            console_transport=self.console_transport,
        )
        return self.guarded_client(client) if guarded else client

    def _emulator_pid(self) -> int:
        self.verify()
        assert self.guard is not None
        return self.guard.identity.emulator_pid

    def request_shutdown(self) -> None:
        pid = self._emulator_pid()
        assert self.guard is not None
        self.guard.action(lambda: os.kill(pid, signal.SIGUSR1), allow_clean_exit=True)

    def wait(self, timeout: float) -> int | None:
        assert self.proc is not None
        try:
            code = self.proc.wait(timeout=timeout)
            if self._thread is not None:
                self._thread.join(timeout=2.0)
            if code != 0 and self.scored_log_files is not None:
                # The wrapper and completed lease can establish a workload
                # failure even when its boot log has since been replaced.
                try:
                    outcome = self.guest_exit_outcome()
                    assert self.guard is not None
                    identity = self.guard.identity
                    lease = self.guard.read_text(identity.lease_path, require_live=False)
                    if (outcome["exit"] != code or outcome["relay_exit"] != code
                            or not _completed_snapshot_matches(lease, identity)
                            or _matching_receipt_lease(lease, identity)["exit_status"]
                            != outcome["lease_exit_status"]):
                        raise LifecycleLeaseError(f"relay exit {code} lacks a matching bound exit")
                except (LifecycleLeaseError, OSError) as exc:
                    self._workload_exit_refusal = f"workload exit custody refusal: {exc}"
                    raise LifecycleLeaseError(self._workload_exit_refusal) from exc
                self._bound_failed_exit = outcome
                raise WorkloadShutdownFailed(outcome)
            self.verify(require_live=False)
            return code
        except subprocess.TimeoutExpired:
            return None

    def wrapper_text(self) -> str:
        return "".join(self._lines)

    def stop_for_cleanup(self, work: Path, result: dict) -> None:
        try:
            if self.guard is not None:
                self.terminate()
            elif self._unbound_relay_cleanup is not None:
                result["unbound_relay_cleanup"] = self._unbound_relay_cleanup
            elif self._unbound_cleanup_error is not None:
                result["cleanup_error"] = self._unbound_cleanup_error
            elif self.is_running():
                result["unbound_relay_cleanup"] = stop_unbound_relay(self.proc, None)
        except (OSError, subprocess.TimeoutExpired) as exc:
            result["cleanup_error"] = str(exc)
        if self.is_running():
            result["cleanup_pending"] = str(work)
            print(f"relay still running; retained private clone at {work}")

    def _lease_permits_signal(self, *, pgid: int | None = None, allow_exited: bool = False) -> bool:
        if self.guard is None:
            return True
        try:
            self.verify()
            return True
        except LifecycleLeaseExited:
            return allow_exited
        except LifecycleLeaseError:
            if not allow_exited or pgid is None:
                return False
            # If the relay (invocation_pid) exited and reparented our wrapper/emulator
            # to PID 1, revalidate_lifecycle_lease rejects _is_descendant even though
            # the pinned lease still belongs to this run's dedicated session PGID.
            identity = self.guard.identity
            try:
                lease = newworld.key_value_file(identity.lease_path)
            except OSError:
                return False
            if (
                lease.get("label") != identity.label
                or lease.get("start") != str(identity.start)
                or lease.get("rundir") != identity.rundir_text
                or Path(lease.get("binary", "") or "/dev/null").resolve() != identity.binary
            ):
                return False
            for pid in (identity.wrapper_pid, identity.emulator_pid):
                try:
                    if os.getpgid(pid) == pgid:
                        return True
                except OSError:
                    continue
            return False

    def terminate(self) -> None:
        if self.proc is None:
            return
        pgid = getattr(self, "_pgid", None)
        self._pgid = None
        if self.proc.poll() is not None:
            if pgid is not None and self._lease_permits_signal(pgid=pgid, allow_exited=True):
                _kill_process_group(pgid, signal.SIGKILL)
            return
        if not self._lease_permits_signal(pgid=pgid, allow_exited=False):
            return
        try:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                if pgid is not None:
                    _kill_process_group(pgid, signal.SIGKILL)
                self.proc.kill()
                self.proc.wait(timeout=5.0)
        finally:
            if pgid is not None:
                _kill_process_group(pgid, signal.SIGKILL)


class LeaseBoundClient:
    """Recheck the bound run around each VNC/RPC call, not just connection setup."""

    def __init__(self, runner: SlotRunner, client):
        self.runner = runner
        self.client = client

    def __getattr__(self, name):
        member = getattr(self.client, name)
        if name == "close":
            return member
        if callable(member):
            return lambda *args, **kwargs: self.runner.action(lambda: member(*args, **kwargs))
        self.runner.verify()
        return member


def wait_for_port(port: int, timeout: float = 15.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                return True
        except OSError:
            time.sleep(0.2)
    return False


def classify_lease_refusal(
    runner: SlotRunner | None, exc: LifecycleLeaseError,
) -> dict[str, object]:
    """Turn a runner's lease refusal into its recorded verdict (#1879)."""
    record: dict[str, object] = {"verdict": "FATAL-HARNESS", "reason": str(exc)}
    if not isinstance(exc, LifecycleLeaseExited):
        return record
    if runner is None:
        record["guest_exit_refusal"] = "no slot run is bound"
        return record
    try:
        # Only the scored-workload wait path has already verified the exit.
        # RelayExitEvidence uses the existing guard and has no workload state.
        outcome = exc.outcome if isinstance(exc, WorkloadShutdownFailed) else runner.guest_exit_outcome()
    except LifecycleLeaseError as settle_exc:
        record["guest_exit_refusal"] = str(settle_exc)
        return record
    except Exception as settle_exc:  # noqa: BLE001 -- the verdict path must not raise
        record["guest_exit_refusal"] = f"{type(settle_exc).__name__}: {settle_exc}"
        return record
    return {
        "verdict": "FAIL",
        "reason": f"guest exited during the run: {exc}",
        "slot_outcome": outcome,
    }


def format_slot_outcome(outcome: dict[str, object]) -> str:
    return f"slot EXIT={outcome['exit']} TIMED_OUT={int(bool(outcome['timed_out']))}"


@runtime_checkable
class SnapshotTransport(Protocol):
    """Pluggable Layer-1 snapshot transport used by GuestSession."""

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot: ...


class FilePollSnapshotTransport:
    """Launch-time ``NS_UI_DUMP_DIR`` file-poll handshake (``ns_ui.req`` / ``ns_ui.done``)."""

    def __init__(self, dump_dir: Path, *, qualified: bool = False):
        self.dump_dir = Path(dump_dir)
        self.qualified = bool(qualified)

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        if self.qualified:
            with uidump.foreground_snapshots():
                return uidump.snapshot(self.dump_dir, timeout=timeout)
        return uidump.snapshot(self.dump_dir, timeout=timeout)


class RpcMailboxSnapshotTransport:
    """Live-attachable C2.0 RPC snapshot transport (``RPC_METHOD_UI_SNAPSHOT``, ``id=17``)."""

    def __init__(
        self,
        client: rpc.RpcClient | LeaseBoundClient | Callable[[], Any],
        *,
        method_id: int = METHOD_UI_SNAPSHOT,
    ):
        self._client = client
        self.method_id = method_id

    def _resolve_client(self):
        return self._client() if callable(self._client) else self._client

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        del timeout  # C2.0 string RPC uses the connected socket timeout
        payload = self._resolve_client().invoke_get_string(self.method_id)
        if not payload or not payload.strip():
            raise rpc.RpcError(f"RPC method {self.method_id} returned empty UI snapshot")
        raw = json.loads(payload)
        if not isinstance(raw, dict):
            raise ValueError("RPC UI snapshot payload must be a JSON object")
        return uidump.Snapshot(raw)


@dataclass
class RestartEpoch:
    """One in-process generation recorded across a same-PID Restart (#3360/#3411)."""

    epoch: int
    start_offset: int
    end_offset: int
    emu_pid: int
    start: int
    rundir: str
    boot_log: Path
    vnc_port: int
    native_retained: bool | None = None


class GuestSession:
    """Facade owning one guest boot, exact slot lease, VNC/RPC, Restart, and shutdown.

    Layer-1 contract (``ARCHITECTURE.md`` §3):
      * Outer admission (``shared`` vs ``exclusive``) and optional private clone +
        Software Update schedule edit.
      * Exact slot-lease identity (``emu_pid``, ``start``, ``rundir``) — never
        scraped from stdout or ``boot.log``.
      * Dynamic VNC port resolution (slot ``prefs`` ``vncport`` or ``sse2e.ports``).
      * Lease-bound C2.0 RPC attachment (``[RPC] C2.0 server listening at ...``).
      * In-process same-PID Restart across epochs without changing ``emu_pid``,
        ``start``, ``rundir``, ``boot.log``, or VNC port.
      * Progress-aware authentic shutdown via ``sse2e.shutdown_wait``.
      * Pluggable snapshot transport (file-poll ``NS_UI_DUMP_DIR`` or C2.0 RPC).
    """

    def __init__(
        self,
        media: Path,
        dump_dir: Path,
        *,
        slot: int | None = None,
        profile: str = BENCHMARK_PROFILE,
        extra_env: dict[str, str] | None = None,
        emulator_args: tuple[str, ...] = (),
        timeout: int = 360,
        admission_mode: str = "shared",
        allow_exclusive_admission: bool = False,
        native: native_nvram.LaunchInputs | None = None,
        measured: bool = False,
        clone_dest: Path | None = None,
        su_mode: str | None = None,
        snapshot_transport: SnapshotTransport | None = None,
        foreground_qualified: bool = False,
        finder_shadow: bool = True,
        finder_vm_terminal: Callable[..., dict] | None = None,
        host_exclusive_lease: HostExclusiveLease | None = None,
        runner_factory: Callable[..., SlotRunner] | None = None,
        vnc_factory: Callable[..., Any] | None = None,
        rpc_factory: Callable[[Path, float], rpc.RpcClient] | None = None,
        console_transport: str | None = None,
        console_session_id: int = 1,
        rpc_console_factory: Callable[..., Any] | None = None,
    ):
        if admission_mode not in ("shared", "exclusive", "direct"):
            raise ValueError(
                f"unknown admission_mode {admission_mode!r}; expected 'shared', 'exclusive', or 'direct'"
            )
        self.console_transport = resolve_console_transport(console_transport)
        self.console_session_id = int(console_session_id)
        if self.console_session_id <= 0:
            raise ValueError("console_session_id must be positive")
        self.source_media = Path(media)
        self.clone_dest = Path(clone_dest) if clone_dest is not None else None
        self.media = self.clone_dest if self.clone_dest is not None else self.source_media
        self.dump_dir = Path(dump_dir)
        self.slot = slot
        self.profile = profile
        self.foreground_qualified = bool(foreground_qualified)
        self.extra_env = dict(extra_env or {})
        # A host opt-out or a sensitive lane always wins over a runner flag.
        # Unknown settings fail closed. Nothing is armed inside the guest.
        self.finder_shadow = (
            finder_shadow is True and not measured
            and self.extra_env.get("NS_OPENGL_SPIKE_TIMINGS") != "1"
            and not os.environ.get("NS_E2E_TREATMENT_ENV")
            and os.environ.get(REQUIRE_HEARTBEAT_QUIET_ENV) != "1"
            and os.environ.get("NS_E2E_FINDER_SHADOW", "1") == "1"
        )
        self.finder_vm_terminal = finder_vm_terminal
        self.finder_memory_unavailable: LifecycleLeaseIdentity | None = None
        if self.foreground_qualified:
            self.extra_env.setdefault("NS_UI_FOREGROUND_SNAPSHOT", "1")
        _apply_console_transport_env(self.extra_env, self.console_transport)
        self.emulator_args = tuple(emulator_args)
        self.timeout = timeout
        self.admission_mode = admission_mode
        self.allow_exclusive_admission = allow_exclusive_admission
        self.native = native
        self.measured = measured
        self.su_mode = su_mode
        self.su_result: dict[str, Any] = {}
        self.admission: dict[str, object] | None = None
        self.host_exclusive_lease = host_exclusive_lease
        self._runner_factory = runner_factory or SlotRunner
        self._vnc_factory = vnc_factory or Vnc
        self._rpc_factory = rpc_factory or rpc.RpcClient.connect
        self._rpc_console_factory = rpc_console_factory
        self._stack = ExitStack()
        self._runner: SlotRunner | None = None
        self._vnc_client: Any = None
        self._console_client: Any = None
        self._rpc_client: Any = None
        self._vnc_port: int = 0
        self._snapshot_transport: SnapshotTransport = (
            snapshot_transport
            or FilePollSnapshotTransport(self.dump_dir, qualified=self.foreground_qualified)
        )
        self.epoch: int = 0
        self._epoch_offset: int = 0
        self.restart_history: list[RestartEpoch] = []

    @property
    def runner(self) -> SlotRunner:
        if self._runner is None:
            raise LifecycleLeaseError("GuestSession has not started")
        return self._runner

    @property
    def guard(self) -> LifecycleLeaseGuard:
        guard = self.runner.guard
        if guard is None:
            raise LifecycleLeaseError("GuestSession has no bound lifecycle lease")
        return guard

    @property
    def lease_identity(self) -> LifecycleLeaseIdentity:
        """Exact slot-lease identity (``emu_pid``, ``start``, ``rundir``)."""
        return self.guard.identity

    @property
    def boot_log(self) -> Path:
        return self.runner.boot_log

    @property
    def snapshot_transport(self) -> SnapshotTransport:
        return self._snapshot_transport

    @snapshot_transport.setter
    def snapshot_transport(self, transport: SnapshotTransport) -> None:
        self._snapshot_transport = transport

    def admit(self) -> dict[str, object] | None:
        """Verify outer admission and prepare private clone / SU schedule if requested."""
        if self.clone_dest is not None and not self.clone_dest.exists():
            clone_disk(self.source_media, self.clone_dest)
            self.media = self.clone_dest
        if self.su_mode is not None:
            apply_su_schedule(self.su_mode, self.source_media, self.media, self.su_result)
        if self.admission_mode == "shared":
            self.admission = _shared_boot_admission(
                allow_exclusive=self.allow_exclusive_admission
            )
        elif self.admission_mode == "exclusive":
            if self.host_exclusive_lease is not None:
                self._stack.enter_context(self.host_exclusive_lease)
                self.admission = {
                    "mode": "exclusive",
                    "token": self.host_exclusive_lease.token,
                    "owner_pid": self.host_exclusive_lease.owner_pid,
                }
            else:
                self.admission = {"mode": "exclusive", "slot_exclusive": True}
        else:
            self.admission = {"mode": "direct"}
        return self.admission

    def start(self) -> LifecycleLeaseIdentity:
        """Admit, launch the slot-owned guest, and pin its exact lease identity."""
        try:
            if self.admission is None:
                self.admit()
            slot_exclusive = self.admission_mode == "exclusive"
            functional_admission = self.admission_mode == "shared"
            runner_kwargs: dict[str, Any] = {
                "profile": self.profile,
                "extra_env": self.extra_env,
                "emulator_args": self.emulator_args,
                "timeout": self.timeout,
                "slot_exclusive": slot_exclusive,
                "native": self.native,
                "functional_admission": functional_admission,
                "measured": self.measured,
            }
            if _callable_accepts_kwarg(self._runner_factory, "console_transport"):
                runner_kwargs["console_transport"] = self.console_transport
            self._runner = self._runner_factory(
                self.media,
                self.dump_dir,
                self.slot,
                **runner_kwargs,
            )
            self._runner.start()
            self.epoch = 0
            self._epoch_offset = 0
            return self.lease_identity
        except BaseException:
            self.close()
            raise

    def verify(self, *, require_live: bool = True) -> None:
        self.runner.verify(require_live=require_live)

    def action(self, callback):
        return self.runner.action(callback)

    def log_text(self) -> str:
        return self.runner.log_text()

    def current_log_slice(self) -> str:
        """Boot-log text belonging to the active lifecycle epoch only."""
        return self.log_text()[self._epoch_offset:]

    def verify_snapshot_owner(self) -> None:
        """Reject a file mailbox reused by another slot before correlating memory."""
        try:
            fd = os.open(self.dump_dir, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            try:
                owner = json.loads(_read_regular_run_file(fd, "slot-identity.json"))
            finally:
                os.close(fd)
        except (OSError, ValueError) as exc:
            raise LifecycleLeaseError("Missing or unreadable snapshot owner") from exc
        if not isinstance(owner, dict) or any(
                owner.get(k) != v for k, v in self.lease_identity.to_dict().items()):
            raise LifecycleLeaseError("Snapshot owner does not match guest lease")

    def action_with_epoch_log(self, callback):
        """Pass both launch receipts and current epoch text under one live lease."""
        epoch, offset = self.epoch, self._epoch_offset

        def bound(log):
            if self.epoch != epoch or len(log) < offset:
                raise LifecycleLeaseError("Invalid log boundary for current epoch")
            return callback(log, log[offset:])

        result = self.runner.action_with_log(bound)
        if self.epoch != epoch:
            raise LifecycleLeaseError("Action crossed a guest Restart")
        return result

    def resolve_vnc_port(self, legacy_port: int | None = None) -> int:
        """Resolve VNC port from the bound slot prefs or dynamic ``sse2e.ports``."""
        if self._runner is not None and self._runner.run_dir is not None:
            port = self._runner.vnc_port()
            if port > 0:
                self._vnc_port = port
                return port
        if legacy_port is not None:
            self._vnc_port = ports.vnc_port(legacy_port)
            return self._vnc_port
        raise RuntimeError("session has no bound slot VNC port and no legacy port fallback")

    def _attach_guarded_client(self, attr: str, factory_call):
        prior = getattr(self, attr)
        if prior is not None:
            try:
                prior.close()
            except Exception:
                pass
            setattr(self, attr, None)
        created: list[Any] = []

        def _connect():
            client = factory_call()
            created.append(client)
            return client

        try:
            raw_client = self.action(_connect)
            bound = self.runner.guarded_client(raw_client)
        except BaseException:
            # Close raw_client if factory_call() opened a socket before post-action
            # verify() or guarded_client() raised LifecycleLeaseError.
            for client in created:
                try:
                    client.close()
                except Exception:
                    pass
            raise
        setattr(self, attr, bound)
        return bound

    @property
    def console(self) -> Any:
        return self._console_client if self._console_client is not None else self._vnc_client

    @property
    def vnc(self) -> Any:
        return self._vnc_client

    def _expected_console_peer_pid(self, rpc_client: Any) -> int | None:
        if self._runner is not None and getattr(self._runner, "guard", None) is not None:
            return int(self.lease_identity.emulator_pid)
        peer_fn = getattr(rpc_client, "peer_pid", None)
        if callable(peer_fn):
            return int(peer_fn())
        return None

    def _invalidate_console_client(self, reason: str, detail: str = "") -> None:
        if self._console_client is None:
            return
        raw = getattr(self._console_client, "client", self._console_client)
        inv = getattr(raw, "invalidate", None)
        if callable(inv):
            inv(reason=reason, detail=detail)
        try:
            self._console_client.close()
        except Exception:
            pass
        self._console_client = None

    def attach_console(
        self,
        timeout: float | None = None,
        *,
        legacy_port: int | None = None,
    ):
        """Attach the configured console backend (``vnc`` or ``shm``/``rpc``)."""
        if self.console_transport == "vnc":
            if timeout is None and legacy_port is None:
                return self.attach_vnc()
            kwargs: dict[str, Any] = {}
            if timeout is not None:
                kwargs["timeout"] = timeout
            if legacy_port is not None:
                kwargs["legacy_port"] = legacy_port
            return self.attach_vnc(**kwargs)
        effective_timeout = 5.0 if timeout is None else float(timeout)
        rpc_client = (
            self._rpc_client
            if self._rpc_client is not None
            else self.attach_rpc(timeout=effective_timeout)
        )
        expected_pid = self._expected_console_peer_pid(rpc_client)
        # _attach_guarded_client wraps the returned RpcConsole in LeaseBoundClient;
        # unwrap any LeaseBoundClient around rpc_client so per-keystroke RPCs
        # inside type_text/key do not spawn 2*N ps(1) subprocesses mid-chord.
        raw_rpc = rpc_client.client if isinstance(rpc_client, LeaseBoundClient) else rpc_client

        def _make_console():
            return attach_console(
                raw_rpc,
                console_transport=self.console_transport,
                session_id=self.console_session_id,
                expected_peer_pid=expected_pid,
                timeout=effective_timeout,
                owns_rpc=False,
                epoch=self.epoch,
                rpc_console_factory=self._rpc_console_factory,
            )

        return self._attach_guarded_client("_console_client", _make_console)

    def reconnect_console(
        self,
        timeout: float | None = None,
        *,
        legacy_port: int | None = None,
        reconnect_rpc: bool = False,
    ):
        """Invalidate/close any prior console handle and attach a fresh one for this epoch."""
        self._invalidate_console_client("reconnect", "console reconnected")
        if reconnect_rpc and self._rpc_client is not None:
            try:
                self._rpc_client.close()
            except Exception:
                pass
            self._rpc_client = None
        return self.attach_console(timeout=timeout, legacy_port=legacy_port)

    def attach_vnc(self, timeout: float = 15.0, *, legacy_port: int | None = None):
        """Wait for the session's VNC port and attach a ``LeaseBoundClient``."""
        port = self._vnc_port or self.resolve_vnc_port(legacy_port=legacy_port)
        if port <= 0 or not wait_for_port(port, timeout=timeout):
            raise RuntimeError(f"session VNC port {port} did not accept connections")
        return self._attach_guarded_client("_vnc_client", lambda: self._vnc_factory(port=port))

    def attach_rpc(self, timeout: float = 5.0) -> LeaseBoundClient:
        """Discover the C2.0 RPC socket from the lease-guarded log and attach."""
        endpoint = rpc.socket_path_from_log(self.current_log_slice())
        if endpoint is None:
            endpoint = rpc.socket_path_from_log(self.log_text())
        if endpoint is None:
            raise rpc.RpcError("boot log omitted the C2.0 RPC listening endpoint")
        return self._attach_guarded_client(
            "_rpc_client", lambda: self._rpc_factory(endpoint, timeout)
        )

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        """Take one lease-bound UI snapshot through the configured transport."""
        return self.action(lambda: self._snapshot_transport.snapshot(timeout=timeout))

    def await_same_pid_restart(
        self,
        *,
        ready_marker: str = READY_MARKER,
        sysv_marker: str | None = "[SYSV] osVersion=0x0922",
        unwind_timeout: float = 30.0,
        ready_timeout: float = 240.0,
    ) -> RestartEpoch:
        """Advance across an in-process same-PID Restart (#3360/#3411).

        Verifies that ``emu_pid``, ``start``, ``rundir``, ``boot.log``, and VNC
        port all remain identical across the reset boundary while the epoch index
        and log offset advance.
        """
        before_identity = self.lease_identity
        before_log = self.boot_log.resolve()
        before_vnc = (
            (self._vnc_port or self.resolve_vnc_port())
            if self.console_transport == "vnc"
            else 0
        )
        gen0_offset = self._epoch_offset

        deadline = time.monotonic() + unwind_timeout
        full_text = ""
        while time.monotonic() < deadline and self.runner.is_running():
            self.verify(require_live=True)
            full_text = self.log_text()
            slice_text = full_text[gen0_offset:]
            if _has_reset_ack(slice_text) and _find_reset_unwind(full_text, gen0_offset) is not None:
                break
            time.sleep(0.2)
        unwind_hit = _find_reset_unwind(full_text, gen0_offset)
        if unwind_hit is None:
            raise RuntimeError(
                f"same-PID restart did not observe {CUDA_UNWIND_MARKER!r} within {unwind_timeout:.0f}s"
            )
        unwind_idx, matched_unwind = unwind_hit
        gen1_offset = unwind_idx + len(matched_unwind)
        if gen1_offset < len(full_text) and full_text[gen1_offset] == "\n":
            gen1_offset += 1

        ready_deadline = time.monotonic() + ready_timeout
        ready_seen = False
        while time.monotonic() < ready_deadline and self.runner.is_running():
            self.verify(require_live=True)
            full_text = self.log_text()
            gen1_text = full_text[gen1_offset:]
            if ready_marker in gen1_text and (sysv_marker is None or sysv_marker in gen1_text):
                ready_seen = True
                break
            time.sleep(0.2)
        if not ready_seen:
            raise RuntimeError(
                f"same-PID restart did not observe {ready_marker!r} within {ready_timeout:.0f}s"
            )

        after_identity = self.lease_identity
        after_log = self.boot_log.resolve()
        after_vnc = self.resolve_vnc_port() if self.console_transport == "vnc" else 0
        if (
            after_identity.emulator_pid != before_identity.emulator_pid
            or after_identity.start != before_identity.start
            or after_identity.rundir_text != before_identity.rundir_text
            or after_log != before_log
            or after_vnc != before_vnc
        ):
            raise LifecycleLeaseError(
                "same-PID restart changed pinned identity, boot.log, or VNC port"
            )

        native_retained: bool | None = None
        if self.native is not None and self.native.mode == "on":
            native_retained = NVRAM_RESTART_RETAINED_MARKER in full_text[gen1_offset:]

        self.epoch += 1
        self._epoch_offset = gen1_offset
        if self.console_transport != "vnc" or self._console_client is not None:
            self._invalidate_console_client(
                "restart",
                f"guest restarted to epoch {self.epoch}",
            )
            if self.console_transport != "vnc":
                self.console_session_id += 1
        record = RestartEpoch(
            epoch=self.epoch,
            start_offset=gen0_offset,
            end_offset=gen1_offset,
            emu_pid=after_identity.emulator_pid,
            start=after_identity.start,
            rundir=after_identity.rundir_text,
            boot_log=after_log,
            vnc_port=after_vnc,
            native_retained=native_retained,
        )
        self.restart_history.append(record)
        return record

    def shutdown(
        self,
        *,
        timeout: float = 90.0,
        request_sigusr1: bool = True,
        wait_timeout: float | None = None,
    ) -> dict[str, Any]:
        """Request (optional) and await progress-aware authentic guest shutdown."""
        if request_sigusr1:
            self.runner.request_shutdown()
        assert self.runner.proc is not None
        log_path = self.boot_log
        policy = shutdown_wait.WaitPolicy.for_base(timeout)
        wait_result = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(self.runner.proc),
            read_log=shutdown_wait.LogTail(log_path).read,
            policy=policy,
            emu_pid=self.lease_identity.emulator_pid,
        )
        exit_code = self.runner.wait(wait_timeout if wait_timeout is not None else max(30.0, timeout))
        self._invalidate_console_client("exit", "guest shutdown completed")
        log_text = self.log_text()
        current_text = log_text[self._epoch_offset:]
        powerdown = _has_powerdown_ack(current_text)
        vm_info = vm_policy.read(current_text).to_dict()
        outcome = self.runner.slot_outcome()
        out: dict[str, Any] = {
            "exit_code": exit_code,
            "powerdown": powerdown,
            "wait": wait_result.to_dict(),
            "vm_policy": vm_info,
            "slot_outcome": outcome,
            "lease": self.lease_identity.to_dict(),
            "epoch": self.epoch,
        }
        if self.native is not None:
            out["native_nvram"] = {
                "witness": native_nvram.witness(log_text, self.native.mode),
                "store": native_nvram.store_witness(self.native),
            }
        return out

    def close(self) -> None:
        try:
            self._invalidate_console_client("exit", "guest session closed")
            if self._vnc_client is not None:
                try:
                    self._vnc_client.close()
                except Exception:
                    pass
                self._vnc_client = None
            if self._rpc_client is not None:
                try:
                    self._rpc_client.close()
                except Exception:
                    pass
                self._rpc_client = None
            if self._runner is not None:
                self._runner.terminate()
        finally:
            self._stack.close()
            self.admission = None

    def __enter__(self) -> "GuestSession":
        self.start()
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()
