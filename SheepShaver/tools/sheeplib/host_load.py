#!/usr/bin/env python3
"""Dynamic Apple Silicon P-core occupancy and XNU RUSAGE_INFO_V4 scheduler telemetry.

Why this exists
---------------
Kernel 5-minute load averages (`load5`) decay exponentially over 5-10 minutes,
creating a dead-zone where a host whose background work has already finished
still refuses or misclassifies runs, while utility/E-core background work can
inflate `load5` even while P-cores are idle.

This module replaces that lagging proxy with two instantaneous measurements:
  1. Dynamic P-core resolution from `IODeviceTree:/cpus` (`"cluster-type"` = `"P"` vs `"E"`),
     paired with Mach `host_processor_info(..., PROCESSOR_CPU_LOAD_INFO, ...)` tick deltas.
     Core indices are never hardcoded (e.g. `0..3` or `6..9`).
  2. XNU `proc_pid_rusage(pid, RUSAGE_INFO_V4)` via `libproc` (`ri_user_time`,
     `ri_system_time`, `ri_runnable_time`, `ri_instructions`) to measure scheduler
     runqueue starvation directly.

Exact UNMEASURED (load-confounded) rule:
  (d_cpu / d_wall < 0.40) AND ((d_runnable - d_cpu) / d_wall > 0.30 OR pcore_non_self_busy > 75.0%)
Missing or unreadable telemetry fails closed (never UNMEASURED).
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import ctypes
import json
import math
import os
import plistlib
import re
import subprocess
import sys
import threading
import time
from typing import Any, Sequence

PROCESSOR_CPU_LOAD_INFO = 2
CPU_STATE_USER = 0
CPU_STATE_SYSTEM = 1
CPU_STATE_IDLE = 2
CPU_STATE_NICE = 3
CPU_STATE_MAX = 4

RUSAGE_INFO_V4 = 4

CPU_SHARE_CONFOUND_MAX = 0.40
STARVATION_CONFOUND_MIN = 0.30
PCORE_NON_SELF_CONFOUND_MIN = 75.0


class HostLoadError(RuntimeError):
    """Raised when topology, Mach CPU load, or RUSAGE_INFO_V4 telemetry cannot be read."""


@dataclass(frozen=True)
class CpuTopology:
    p_cores: tuple[int, ...]
    e_cores: tuple[int, ...]
    other_cores: tuple[int, ...]
    all_cores: tuple[int, ...]
    source: str


@dataclass(frozen=True)
class CpuLoadSnapshot:
    monotonic_s: float
    per_cpu: dict[int, tuple[int, int, int, int]]


@dataclass(frozen=True)
class PcoreOccupancy:
    p_cores: tuple[int, ...]
    pcore_busy_pct: float
    pcore_non_self_busy: float
    overall_idle_pct: float
    overall_busy_pct: float
    pcore_total_ticks: int
    overall_total_ticks: int


@dataclass(frozen=True)
class PidRusageSnapshot:
    pid: int
    monotonic_s: float
    user_s: float
    system_s: float
    cpu_s: float
    runnable_s: float
    instructions: int


@dataclass(frozen=True)
class PidRusageDelta:
    pid: int
    d_wall: float
    d_user: float
    d_system: float
    d_cpu: float
    d_runnable: float
    d_instructions: int
    cpu_share: float
    starvation: float


@dataclass(frozen=True)
class ConfoundAssessment:
    readable: bool
    confounded: bool
    cpu_share: float | None
    starvation: float | None
    pcore_non_self_busy: float | None
    reason: str


class _MachTimebaseInfo(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


class _RusageInfoV4(ctypes.Structure):
    """macOS arm64 struct rusage_info_v4 (296 bytes; verified against <sys/resource.h>)."""

    _fields_ = [
        ("ri_uuid", ctypes.c_uint8 * 16),
        ("ri_user_time", ctypes.c_uint64),
        ("ri_system_time", ctypes.c_uint64),
        ("ri_pkg_idle_wkups", ctypes.c_uint64),
        ("ri_interrupt_wkups", ctypes.c_uint64),
        ("ri_pageins", ctypes.c_uint64),
        ("ri_wired_size", ctypes.c_uint64),
        ("ri_resident_size", ctypes.c_uint64),
        ("ri_phys_footprint", ctypes.c_uint64),
        ("ri_proc_start_abstime", ctypes.c_uint64),
        ("ri_proc_exit_abstime", ctypes.c_uint64),
        ("ri_child_user_time", ctypes.c_uint64),
        ("ri_child_system_time", ctypes.c_uint64),
        ("ri_child_pkg_idle_wkups", ctypes.c_uint64),
        ("ri_child_interrupt_wkups", ctypes.c_uint64),
        ("ri_child_pageins", ctypes.c_uint64),
        ("ri_child_elapsed_abstime", ctypes.c_uint64),
        ("ri_diskio_bytesread", ctypes.c_uint64),
        ("ri_diskio_byteswritten", ctypes.c_uint64),
        ("ri_cpu_time_qos_default", ctypes.c_uint64),
        ("ri_cpu_time_qos_maintenance", ctypes.c_uint64),
        ("ri_cpu_time_qos_background", ctypes.c_uint64),
        ("ri_cpu_time_qos_utility", ctypes.c_uint64),
        ("ri_cpu_time_qos_legacy", ctypes.c_uint64),
        ("ri_cpu_time_qos_user_initiated", ctypes.c_uint64),
        ("ri_cpu_time_qos_user_interactive", ctypes.c_uint64),
        ("ri_billed_system_time", ctypes.c_uint64),
        ("ri_serviced_system_time", ctypes.c_uint64),
        ("ri_logical_writes", ctypes.c_uint64),
        ("ri_lifetime_max_phys_footprint", ctypes.c_uint64),
        ("ri_instructions", ctypes.c_uint64),
        ("ri_cycles", ctypes.c_uint64),
        ("ri_billed_energy", ctypes.c_uint64),
        ("ri_serviced_energy", ctypes.c_uint64),
        ("ri_interval_max_phys_footprint", ctypes.c_uint64),
        ("ri_runnable_time", ctypes.c_uint64),
    ]


_DARWIN_HANDLES: dict[str, Any] = {}
_TOPOLOGY_CACHE: dict[tuple[str, ...] | None, CpuTopology] = {}


def clear_topology_cache() -> None:
    """Clear the cached IODeviceTree CPU topology (for tests)."""
    _TOPOLOGY_CACHE.clear()


def _decode_cluster_type(value: Any) -> str | None:
    if isinstance(value, bytes):
        raw = value.split(b"\x00", 1)[0].decode("ascii", errors="replace").strip().upper()
        return raw or None
    if isinstance(value, str):
        raw = value.split("\x00", 1)[0].strip().upper()
        return raw or None
    return None


def _decode_cpu_id(value: Any) -> int | None:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value if value >= 0 else None
    if isinstance(value, bytes) and len(value) in (4, 8):
        return int.from_bytes(value, "little")
    return None


def _walk_plist_cpus(node: Any, p_cores: set[int], e_cores: set[int], other_cores: set[int]) -> None:
    if isinstance(node, list):
        for item in node:
            _walk_plist_cpus(item, p_cores, e_cores, other_cores)
        return
    if not isinstance(node, dict):
        return
    cpu_id = _decode_cpu_id(node.get("logical-cpu-id"))
    cluster = _decode_cluster_type(node.get("cluster-type"))
    if cpu_id is not None and cluster is not None:
        if cluster == "P":
            p_cores.add(cpu_id)
        elif cluster == "E":
            e_cores.add(cpu_id)
        else:
            other_cores.add(cpu_id)
    for key, val in node.items():
        if key in ("IORegistryEntryChildren",) or isinstance(val, (list, dict)):
            _walk_plist_cpus(val, p_cores, e_cores, other_cores)


_TEXT_NODE_RE = re.compile(r"^[ |]*\+-o\s+")
_TEXT_CPU_ID_INT_RE = re.compile(r'"logical-cpu-id"\s*=\s*(\d+)\b')
_TEXT_CPU_ID_HEX_RE = re.compile(r'"logical-cpu-id"\s*=\s*<([0-9a-fA-F]+)>')
_TEXT_CLUSTER_STR_RE = re.compile(r'"cluster-type"\s*=\s*<?"([^"]+)">?')
_TEXT_CLUSTER_HEX_RE = re.compile(r'"cluster-type"\s*=\s*<([0-9a-fA-F]+)>')


def parse_ioreg_cpus(raw: bytes | str) -> CpuTopology:
    """Parse `ioreg -p IODeviceTree -n cpus -r -l -w 0 [-a]` into P/E-core logical IDs."""
    raw_bytes = raw.encode("utf-8", errors="replace") if isinstance(raw, str) else raw
    stripped = raw_bytes.lstrip()
    if not stripped:
        raise HostLoadError("empty IODeviceTree:/cpus output")

    p_cores: set[int] = set()
    e_cores: set[int] = set()
    other_cores: set[int] = set()

    if stripped.startswith((b"<?xml", b"<plist")):
        try:
            doc = plistlib.loads(raw_bytes)
        except Exception as exc:
            raise HostLoadError(f"failed to parse ioreg plist: {exc}") from exc
        _walk_plist_cpus(doc, p_cores, e_cores, other_cores)
        source = "ioreg-plist"
    else:
        text = raw_bytes.decode("utf-8", errors="replace")
        cur_id: int | None = None
        cur_cluster: str | None = None

        def flush() -> None:
            nonlocal cur_id, cur_cluster
            if cur_id is not None and cur_cluster is not None:
                if cur_cluster == "P":
                    p_cores.add(cur_id)
                elif cur_cluster == "E":
                    e_cores.add(cur_id)
                else:
                    other_cores.add(cur_id)
            cur_id = None
            cur_cluster = None

        for line in text.splitlines():
            if _TEXT_NODE_RE.match(line):
                flush()
                continue
            m_id = _TEXT_CPU_ID_INT_RE.search(line)
            if m_id:
                cur_id = int(m_id.group(1))
            else:
                m_hex = _TEXT_CPU_ID_HEX_RE.search(line)
                if m_hex:
                    try:
                        cur_id = int.from_bytes(bytes.fromhex(m_hex.group(1)), "little")
                    except ValueError:
                        pass
            m_cl = _TEXT_CLUSTER_STR_RE.search(line)
            if m_cl:
                cur_cluster = _decode_cluster_type(m_cl.group(1))
            else:
                m_cl_hex = _TEXT_CLUSTER_HEX_RE.search(line)
                if m_cl_hex:
                    try:
                        cur_cluster = _decode_cluster_type(bytes.fromhex(m_cl_hex.group(1)))
                    except ValueError:
                        pass
        flush()
        source = "ioreg-text"

    if not p_cores:
        raise HostLoadError("no P-cores (cluster-type='P') found in IODeviceTree:/cpus")

    all_cores = tuple(sorted(p_cores | e_cores | other_cores))
    return CpuTopology(
        p_cores=tuple(sorted(p_cores)),
        e_cores=tuple(sorted(e_cores)),
        other_cores=tuple(sorted(other_cores)),
        all_cores=all_cores,
        source=source,
    )


def resolve_cpu_topology(
    *,
    ioreg_cmd: Sequence[str] | None = None,
    use_cache: bool = True,
) -> CpuTopology:
    """Resolve P/E-core logical CPU IDs dynamically from `IODeviceTree:/cpus`."""
    cache_key = tuple(ioreg_cmd) if ioreg_cmd is not None else None
    if use_cache and cache_key in _TOPOLOGY_CACHE:
        return _TOPOLOGY_CACHE[cache_key]
    cmd = list(ioreg_cmd) if ioreg_cmd is not None else [
        "ioreg", "-p", "IODeviceTree", "-n", "cpus", "-r", "-l", "-w", "0", "-a",
    ]
    try:
        proc = subprocess.run(cmd, capture_output=True, timeout=10, check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise HostLoadError(f"ioreg CPU topology query failed: {exc}") from exc
    if proc.returncode != 0:
        detail = proc.stderr.decode("utf-8", errors="replace").strip()
        raise HostLoadError(f"ioreg exited {proc.returncode}: {detail}")
    topo = parse_ioreg_cpus(proc.stdout)
    if use_cache:
        _TOPOLOGY_CACHE[cache_key] = topo
    return topo


def _darwin_libs() -> dict[str, Any]:
    if _DARWIN_HANDLES:
        return _DARWIN_HANDLES
    if sys.platform != "darwin":
        raise HostLoadError(f"Mach/libproc telemetry requires macOS (got {sys.platform})")
    libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib", use_errno=True)
    libc.mach_host_self.argtypes = []
    libc.mach_host_self.restype = ctypes.c_uint32
    libc.host_processor_info.argtypes = [
        ctypes.c_uint32,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    libc.host_processor_info.restype = ctypes.c_int
    libc.vm_deallocate.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.c_size_t]
    libc.vm_deallocate.restype = ctypes.c_int
    libc.mach_timebase_info.argtypes = [ctypes.POINTER(_MachTimebaseInfo)]
    libc.mach_timebase_info.restype = ctypes.c_int
    mach_task_self = ctypes.c_uint32.in_dll(libc, "mach_task_self_")

    tb_info = _MachTimebaseInfo()
    if libc.mach_timebase_info(ctypes.byref(tb_info)) != 0 or tb_info.denom == 0:
        raise HostLoadError("mach_timebase_info failed")

    try:
        libproc = ctypes.CDLL("/usr/lib/libproc.dylib", use_errno=True)
        rusage_fn = libproc.proc_pid_rusage
    except (OSError, AttributeError):
        libproc = libc
        rusage_fn = libc.proc_pid_rusage
    rusage_fn.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
    rusage_fn.restype = ctypes.c_int

    _DARWIN_HANDLES.update({
        "libc": libc,
        "libproc": libproc,
        "proc_pid_rusage": rusage_fn,
        "mach_task_self": mach_task_self,
        "timebase_scale_s": (tb_info.numer / tb_info.denom) / 1e9,
    })
    return _DARWIN_HANDLES


def sample_processor_load() -> CpuLoadSnapshot:
    """Sample per-CPU cumulative Mach tick counters via host_processor_info."""
    libs = _darwin_libs()
    libc = libs["libc"]
    num_cpus = ctypes.c_uint32(0)
    info_ptr = ctypes.c_void_p()
    info_cnt = ctypes.c_uint32(0)
    kr = libc.host_processor_info(
        libs["mach_host_self"]() if "mach_host_self" in libs else libc.mach_host_self(),
        PROCESSOR_CPU_LOAD_INFO,
        ctypes.byref(num_cpus),
        ctypes.byref(info_ptr),
        ctypes.byref(info_cnt),
    )
    if kr != 0 or not info_ptr.value:
        raise HostLoadError(f"host_processor_info failed with kern_return={kr}")
    try:
        count = int(info_cnt.value)
        ncpus = int(num_cpus.value)
        if ncpus <= 0 or count < ncpus * CPU_STATE_MAX:
            raise HostLoadError(
                f"host_processor_info returned invalid counts ncpus={ncpus} cnt={count}"
            )
        arr = (ctypes.c_uint32 * count).from_address(info_ptr.value)
        per_cpu: dict[int, tuple[int, int, int, int]] = {}
        for cpu_idx in range(ncpus):
            base = cpu_idx * CPU_STATE_MAX
            per_cpu[cpu_idx] = (
                int(arr[base + CPU_STATE_USER]),
                int(arr[base + CPU_STATE_SYSTEM]),
                int(arr[base + CPU_STATE_IDLE]),
                int(arr[base + CPU_STATE_NICE]),
            )
        return CpuLoadSnapshot(monotonic_s=time.monotonic(), per_cpu=per_cpu)
    finally:
        libs["libc"].vm_deallocate(
            libs["mach_task_self"].value,
            info_ptr,
            int(info_cnt.value) * ctypes.sizeof(ctypes.c_uint32),
        )


def compute_pcore_occupancy(
    prev: CpuLoadSnapshot,
    curr: CpuLoadSnapshot,
    p_cores: Sequence[int],
    *,
    self_cpu_s: float | None = 0.0,
    d_wall_s: float | None = None,
) -> PcoreOccupancy:
    """Compute P-core busy% and non-self busy% between two Mach processor snapshots."""
    p_tuple = tuple(sorted(set(int(c) for c in p_cores)))
    if not p_tuple:
        raise HostLoadError("p_cores cannot be empty")
    for c in p_tuple:
        if c not in prev.per_cpu or c not in curr.per_cpu:
            raise HostLoadError(f"P-core {c} absent from Mach host_processor_info snapshot")

    p_busy = 0
    p_total = 0
    for c in p_tuple:
        u0, s0, i0, n0 = prev.per_cpu[c]
        u1, s1, i1, n1 = curr.per_cpu[c]
        du = max(0, u1 - u0)
        ds = max(0, s1 - s0)
        di = max(0, i1 - i0)
        dn = max(0, n1 - n0)
        busy = du + ds + dn
        p_busy += busy
        p_total += busy + di
    if p_total <= 0:
        raise HostLoadError("P-core Mach tick delta is zero")

    common_cores = sorted(set(prev.per_cpu) & set(curr.per_cpu))
    all_busy = 0
    all_idle = 0
    for c in common_cores:
        u0, s0, i0, n0 = prev.per_cpu[c]
        u1, s1, i1, n1 = curr.per_cpu[c]
        all_busy += max(0, u1 - u0) + max(0, s1 - s0) + max(0, n1 - n0)
        all_idle += max(0, i1 - i0)
    all_total = all_busy + all_idle
    if all_total <= 0:
        raise HostLoadError("overall Mach CPU tick delta is zero")

    pcore_busy_pct = (p_busy / p_total) * 100.0
    overall_idle_pct = (all_idle / all_total) * 100.0
    overall_busy_pct = 100.0 - overall_idle_pct

    d_wall = (curr.monotonic_s - prev.monotonic_s) if d_wall_s is None else float(d_wall_s)
    if self_cpu_s is not None and math.isfinite(self_cpu_s) and self_cpu_s > 0.0 and d_wall > 0.0:
        self_pcore_pct = min(pcore_busy_pct, (self_cpu_s / (d_wall * len(p_tuple))) * 100.0)
        pcore_non_self_busy = max(0.0, pcore_busy_pct - self_pcore_pct)
    else:
        pcore_non_self_busy = pcore_busy_pct

    return PcoreOccupancy(
        p_cores=p_tuple,
        pcore_busy_pct=round(pcore_busy_pct, 2),
        pcore_non_self_busy=round(pcore_non_self_busy, 2),
        overall_idle_pct=round(overall_idle_pct, 2),
        overall_busy_pct=round(overall_busy_pct, 2),
        pcore_total_ticks=p_total,
        overall_total_ticks=all_total,
    )


def sample_pid_rusage(pid: int) -> PidRusageSnapshot:
    """Sample XNU proc_pid_rusage(pid, RUSAGE_INFO_V4) via libproc."""
    if int(pid) <= 0:
        raise HostLoadError(f"invalid pid {pid}")
    if ctypes.sizeof(_RusageInfoV4) != 296:
        raise HostLoadError(f"unexpected sizeof(_RusageInfoV4)={ctypes.sizeof(_RusageInfoV4)}")
    libs = _darwin_libs()
    ri = _RusageInfoV4()
    rc = libs["proc_pid_rusage"](int(pid), RUSAGE_INFO_V4, ctypes.byref(ri))
    if rc != 0:
        err = ctypes.get_errno()
        raise HostLoadError(f"proc_pid_rusage(pid={pid}) failed rc={rc} errno={err}")
    scale = libs["timebase_scale_s"]
    user_s = float(ri.ri_user_time) * scale
    system_s = float(ri.ri_system_time) * scale
    runnable_s = float(ri.ri_runnable_time) * scale
    return PidRusageSnapshot(
        pid=int(pid),
        monotonic_s=time.monotonic(),
        user_s=user_s,
        system_s=system_s,
        cpu_s=user_s + system_s,
        runnable_s=runnable_s,
        instructions=int(ri.ri_instructions),
    )


def compute_rusage_delta(prev: PidRusageSnapshot, curr: PidRusageSnapshot) -> PidRusageDelta:
    """Compute interval CPU share and runqueue starvation from two RUSAGE_INFO_V4 snapshots."""
    if prev.pid != curr.pid:
        raise HostLoadError(f"PID mismatch in rusage delta: {prev.pid} vs {curr.pid}")
    d_wall = curr.monotonic_s - prev.monotonic_s
    if not math.isfinite(d_wall) or d_wall <= 0.0:
        raise HostLoadError(f"non-positive wall interval in rusage delta: {d_wall}")
    d_user = curr.user_s - prev.user_s
    d_system = curr.system_s - prev.system_s
    d_cpu = curr.cpu_s - prev.cpu_s
    d_runnable = curr.runnable_s - prev.runnable_s
    d_instructions = curr.instructions - prev.instructions
    if d_cpu < 0.0 or d_runnable < 0.0 or d_instructions < 0:
        raise HostLoadError("monotonic rusage counter decreased (possible PID reuse)")
    cpu_share = d_cpu / d_wall
    starvation = (d_runnable - d_cpu) / d_wall
    return PidRusageDelta(
        pid=curr.pid,
        d_wall=d_wall,
        d_user=d_user,
        d_system=d_system,
        d_cpu=d_cpu,
        d_runnable=d_runnable,
        d_instructions=d_instructions,
        cpu_share=cpu_share,
        starvation=starvation,
    )


def _finite_nonneg(value: float | None) -> bool:
    return value is not None and math.isfinite(value) and value >= 0.0


def assess_load_confound(
    *,
    d_wall: float | None,
    d_cpu: float | None,
    d_runnable: float | None,
    pcore_non_self_busy: float | None,
    cpu_share_threshold: float = CPU_SHARE_CONFOUND_MAX,
    starvation_threshold: float = STARVATION_CONFOUND_MIN,
    pcore_threshold: float = PCORE_NON_SELF_CONFOUND_MIN,
) -> ConfoundAssessment:
    """Apply exact UNMEASURED (load-confounded) rule; missing metrics fail closed."""
    if (
        d_wall is None
        or not math.isfinite(d_wall)
        or d_wall <= 0.0
        or not _finite_nonneg(d_cpu)
        or not _finite_nonneg(d_runnable)
        or not _finite_nonneg(pcore_non_self_busy)
    ):
        return ConfoundAssessment(
            readable=False,
            confounded=False,
            cpu_share=None,
            starvation=None,
            pcore_non_self_busy=None,
            reason="missing or unreadable host/rusage telemetry (fail-closed)",
        )
    assert d_cpu is not None and d_runnable is not None and pcore_non_self_busy is not None
    cpu_share = d_cpu / d_wall
    starvation = (d_runnable - d_cpu) / d_wall
    confounded = (cpu_share < cpu_share_threshold) and (
        (starvation > starvation_threshold) or (pcore_non_self_busy > pcore_threshold)
    )
    if confounded:
        triggers = []
        if starvation > starvation_threshold:
            triggers.append(f"starvation={starvation:.3f} > {starvation_threshold:g}")
        if pcore_non_self_busy > pcore_threshold:
            triggers.append(f"pcore_non_self_busy={pcore_non_self_busy:.1f}% > {pcore_threshold:g}%")
        reason = (
            f"cpu_share={cpu_share:.3f} < {cpu_share_threshold:g} and "
            + " & ".join(triggers)
        )
    else:
        reason = (
            f"cpu_share={cpu_share:.3f}, starvation={starvation:.3f}, "
            f"pcore_non_self_busy={pcore_non_self_busy:.1f}%"
        )
    return ConfoundAssessment(
        readable=True,
        confounded=confounded,
        cpu_share=round(cpu_share, 4),
        starvation=round(starvation, 4),
        pcore_non_self_busy=round(pcore_non_self_busy, 2),
        reason=reason,
    )


def sample_window(
    *,
    interval_s: float = 0.25,
    pid: int | None = None,
    ioreg_cmd: Sequence[str] | None = None,
) -> dict[str, Any]:
    """Measure one live interval of dynamic P-core occupancy (and optional RUSAGE_INFO_V4)."""
    if interval_s <= 0.0:
        raise HostLoadError("interval_s must be positive")
    topo = resolve_cpu_topology(ioreg_cmd=ioreg_cmd)
    cpu0 = sample_processor_load()
    ru0 = sample_pid_rusage(pid) if pid is not None else None
    threading.Event().wait(interval_s)
    cpu1 = sample_processor_load()
    ru1 = sample_pid_rusage(pid) if pid is not None else None

    rusage_delta = compute_rusage_delta(ru0, ru1) if (ru0 is not None and ru1 is not None) else None
    self_cpu_s = rusage_delta.d_cpu if rusage_delta is not None else 0.0
    d_wall_s = rusage_delta.d_wall if rusage_delta is not None else (cpu1.monotonic_s - cpu0.monotonic_s)
    occ = compute_pcore_occupancy(
        cpu0,
        cpu1,
        topo.p_cores,
        self_cpu_s=self_cpu_s,
        d_wall_s=d_wall_s,
    )
    out: dict[str, Any] = {
        "p_cores": list(topo.p_cores),
        "e_cores": list(topo.e_cores),
        "topology_source": topo.source,
        "interval_s": round(d_wall_s, 4),
        "pcore_busy_pct": occ.pcore_busy_pct,
        "pcore_non_self_busy": occ.pcore_non_self_busy,
        "overall_idle_pct": occ.overall_idle_pct,
        "overall_busy_pct": occ.overall_busy_pct,
    }
    if rusage_delta is not None:
        confound = assess_load_confound(
            d_wall=rusage_delta.d_wall,
            d_cpu=rusage_delta.d_cpu,
            d_runnable=rusage_delta.d_runnable,
            pcore_non_self_busy=occ.pcore_non_self_busy,
        )
        out.update({
            "pid": pid,
            "d_cpu": round(rusage_delta.d_cpu, 6),
            "d_runnable": round(rusage_delta.d_runnable, 6),
            "d_instructions": rusage_delta.d_instructions,
            "cpu_share": confound.cpu_share,
            "starvation": confound.starvation,
            "confounded": confound.confounded,
            "confound_reason": confound.reason,
        })
    return out


def _cli(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Dynamic P-core + RUSAGE_INFO_V4 host load probe")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_topo = sub.add_parser("topology", help="Resolve dynamic P/E-core logical IDs from IODeviceTree")
    p_topo.add_argument("--json", action="store_true")
    p_samp = sub.add_parser("sample", help="Sample P-core occupancy and optional PID RUSAGE_INFO_V4")
    p_samp.add_argument("--interval", type=float, default=0.25)
    p_samp.add_argument("--pid", type=int, default=None)
    p_samp.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "topology":
            topo = resolve_cpu_topology()
            if args.json:
                print(json.dumps(asdict(topo), sort_keys=True))
            else:
                print(
                    f"p_cores={','.join(map(str, topo.p_cores))} "
                    f"e_cores={','.join(map(str, topo.e_cores))} "
                    f"source={topo.source}"
                )
            return 0
        data = sample_window(interval_s=args.interval, pid=args.pid)
        if args.json:
            print(json.dumps(data, sort_keys=True))
        else:
            parts = [
                f"pcore_busy_pct={data['pcore_busy_pct']:.2f}",
                f"pcore_non_self_busy={data['pcore_non_self_busy']:.2f}",
                f"overall_idle_pct={data['overall_idle_pct']:.2f}",
                f"pcore_cores={','.join(map(str, data['p_cores']))}",
            ]
            if "pid" in data:
                parts.extend([
                    f"emu_pid={data['pid']}",
                    f"cpu_share={data['cpu_share']:.4f}",
                    f"starvation={data['starvation']:.4f}",
                    f"d_instructions={data['d_instructions']}",
                    f"confounded={1 if data['confounded'] else 0}",
                ])
            print(" ".join(parts))
        return 0
    except HostLoadError as exc:
        print(f"host_load error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(_cli())
