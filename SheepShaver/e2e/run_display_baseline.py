#!/usr/bin/env python3
"""Phase 0 matched Standard Display vs. ATI Rage 128 Pro control runner.

Targets universal Mac OS 9.2.2 (v02.28 ROM, newworld-native-product-v0228,
Coherent Memory, Apple silicon macOS) without altering run_newworld_benchmark.py's
Mac OS 9.2.1 newworld-e2e contract.

Each boot runs in a fresh child process under shared count-based boot admission
(`ns-host-lease shared`), clones its input disk privately, verifies exact slot
lease identity (`exact_lease_identity`), confirms attained 32-bit guest mode
(`640x480x32` or `1024x768x32`) and active display driver/framebuffer before
opening the measured phase window, records host retired instructions via
`proc_pid_rusage(RUSAGE_INFO_V4)`, lightweight `NS_JIT_PHASE_LEDGER=1` phase
metrics, `[READY-WORK]`, `[JIT-ILOOKUP*]`, `ss-fastpath.py` state, `[EXC]`
interrupts, `DSErrCode [$AF0]` transitions, and requires authentic Cuda
powerdown (`exit_code == 0`).
"""
from __future__ import annotations

import argparse
import ctypes
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import stat
import statistics
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any

from PIL import Image

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

from run_ati_video import wait_for_desktop  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    native_nvram,
    newworld as nw_mod,
    observe,
    phase_profile,
    rpc,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, file_sha256  # noqa: E402

PROFILE = "newworld-native-product-v0228"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk")
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "qd-baseline-probe" / "QdBaselineProbe.bin"

# Keep every non-adapter flag identical to newworld-native-product-v0228 so
# Standard (C) and Rage 128 Pro (T) differ strictly on the display route.
STANDARD_DISPLAY_ENV: dict[str, str] = dict.fromkeys(
    (
        "NS_M18_DEV_ATI",
        "NS_M18_ATI_APERTURES",
        "NS_M18_ATI_AGP_TOPOLOGY",
        "NS_M18_ATI_PM4_2D",
        "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
        "NS_M18_RAGE128PS_FINDER_HOSTDATA",
        "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
    ),
    "0",
)

STANDARD_SCANOUT_RE = re.compile(
    r"^\[M11-FB\] aperture mapped: .*\(NewSheep display, quiet\)$", re.M
)
RAGE_IDENTITY_RE = re.compile(
    r"^\[ATI-RAGE128PS-SPIKE\] identity only: authored ATY,Rage128Ps\b.*no user NDRV",
    re.M,
)
ARCH_FINAL_RE = re.compile(
    r"^\[ARCHITECTURE\] architecture=coherent source=\S+ rom=v02\.28 vm=(on|off)\b.*$",
    re.M,
)
SYSV_922_RE = re.compile(r"^\[SYSV\] osVersion=0x0922\b", re.M)
READY_WORK_RE = re.compile(
    r"^\[READY-WORK\] blocks=(\d+) comp=(\d+) jNK=(\d+) jDR=(\d+) "
    r"jRAM=(\d+) jARN=(\d+) j2i=(\d+)$",
    re.M,
)
READY_INSN_RE = re.compile(
    r"^\[READY-INSN\] instructions=(\d+) cycles=(\d+) "
    r"exc=(\d+)/(\d+)/(\d+)/(\d+)/(\d+)/(\d+)/(\d+)$",
    re.M,
)
READY_CPU_RE = re.compile(
    r"^\[READY-CPU\] cpu_s=([\d.]+) user_s=([\d.]+) sys_s=([\d.]+) wall_s=([\d.]+)",
    re.M,
)
ILOOKUP_RE = re.compile(
    r"^\[JIT-ILOOKUP\] phase=(ready|exit) armed=(\d+) .*?\bhits=(\d+) "
    r"ram_src_hits=(\d+) .*?\bmiss_range=(\d+) miss_mask=(\d+)",
    re.M,
)
ILOOKUP_ARENA_RE = re.compile(
    r"^\[JIT-ILOOKUP-ARENA\] phase=(ready|exit) armed=(\d+) sites_bclr=\d+ "
    r"hits=(\d+) miss_range=(\d+) miss_mask=(\d+).*?"
    r"bcctr_hits=(\d+) bcctr_miss_range=(\d+) bcctr_miss_mask=(\d+)",
    re.M,
)
ILOOKUP_RAM_RE = re.compile(
    r"^\[JIT-ILOOKUP-RAM\] phase=(ready|exit) armed=(\d+) sites_bclr=\d+ "
    r"hits=(\d+) miss_not_ram=(\d+) miss_mask=(\d+).*?\bhits_ir0=(\d+)",
    re.M,
)
EXC_EXIT_RE = re.compile(
    r"^\[EXC\] delivered_dec=(\d+) deferred_ee=(\d+) deferred_depth=(\d+) "
    r"deferred_native=(\d+) delivered_sc=(\d+) delivered_program=(\d+)"
    r"(?: delivered_ext=(\d+))?$",
    re.M,
)
ATI_PM4_RE = re.compile(
    r"^\[ATI-PM4\] generation=(\d+) launches=(\d+) gart_fail=(\d+) .*?\bmalformed=(\d+)$",
    re.M,
)
ATI_2D_RE = re.compile(
    r"^\[ATI-2D-REJECTS\] generation=(\d+) total=(\d+) buckets=(\d+) dropped=(\d+) "
    r"general=(\d+) paint=\{acc:(\d+),rej:(\d+)\} copy=\{acc:(\d+),rej:(\d+)\} "
    r"blit92=\{acc:(\d+),rej:(\d+)\} type0_trigger=\{acc:(\d+),rej:(\d+)\} "
    r"hostdata_general_acc=(\d+) raster=\{paint:(\d+),hostdata:(\d+)\} "
    r"paint_multi=\{acc:(\d+),rej:(\d+)\}",
    re.M,
)
QD_READY_RE = re.compile(
    r"^\[APP\] frontApp='QdBaselineProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Baseline Ready' ticks=(\d+)$",
    re.M,
)
QD_RUNNING_RE = re.compile(
    r"^\[APP\] frontApp='QdBaselineProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Baseline Running' ticks=(\d+)$",
    re.M,
)
QD_DONE_RE = re.compile(
    r"^\[APP\] frontApp='QdBaselineProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(QD Baseline Done|QD Baseline Fail)' ticks=(\d+)$",
    re.M,
)
FINDER_RETURN_RE = re.compile(
    r"^\[APP\] frontApp='Finder' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='[^']*' ticks=(\d+)$",
    re.M,
)

RPC_METHOD_DISPLAY_RESIZE = 45
RUSAGE_INFO_V4 = 4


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


# Lazy-loaded macOS libSystem handle so offline unit tests can import this module on Linux CI.
_LIBC: ctypes.CDLL | None = None
_TB_INFO: "_MachTimebaseInfo | None" = None


# mach_timebase_info converts ri_user_time / ri_system_time ticks to nanoseconds on Apple silicon.
class _MachTimebaseInfo(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


def _darwin_rusage_libc() -> tuple[ctypes.CDLL, _MachTimebaseInfo]:
    global _LIBC, _TB_INFO
    if _LIBC is not None and _TB_INFO is not None:
        return _LIBC, _TB_INFO
    if sys.platform != "darwin":
        raise RuntimeError(f"proc_pid_rusage requires macOS (current platform: {sys.platform})")
    libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib", use_errno=True)
    libc.proc_pid_rusage.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
    libc.proc_pid_rusage.restype = ctypes.c_int
    tb_info = _MachTimebaseInfo()
    libc.mach_timebase_info(ctypes.byref(tb_info))
    _LIBC = libc
    _TB_INFO = tb_info
    return libc, tb_info


def sample_pid_rusage(pid: int) -> dict[str, Any]:
    """Read exact process retired instructions and wakeups via proc_pid_rusage."""
    if ctypes.sizeof(_RusageInfoV4) != 296:
        raise RuntimeError(f"unexpected sizeof(_RusageInfoV4)={ctypes.sizeof(_RusageInfoV4)}")
    libc, tb_info = _darwin_rusage_libc()
    ri = _RusageInfoV4()
    rc = libc.proc_pid_rusage(int(pid), RUSAGE_INFO_V4, ctypes.byref(ri))
    if rc != 0:
        err = ctypes.get_errno()
        raise RuntimeError(f"proc_pid_rusage(pid={pid}) failed rc={rc} errno={err}")
    scale_ns = (tb_info.numer / tb_info.denom) if tb_info.denom else 1.0
    user_s = (int(ri.ri_user_time) * scale_ns) / 1e9
    sys_s = (int(ri.ri_system_time) * scale_ns) / 1e9
    return {
        "ri_instructions": int(ri.ri_instructions),
        "ri_cycles": int(ri.ri_cycles),
        "ri_user_s": round(user_s, 6),
        "ri_system_s": round(sys_s, 6),
        "ri_cpu_s": round(user_s + sys_s, 6),
        "ri_interrupt_wkups": int(ri.ri_interrupt_wkups),
        "ri_pkg_idle_wkups": int(ri.ri_pkg_idle_wkups),
        "ri_pageins": int(ri.ri_pageins),
        "wall_monotonic_s": time.monotonic(),
        "loadavg": list(os.getloadavg()),
    }


def delta_rusage(before: dict[str, Any], after: dict[str, Any]) -> dict[str, Any]:
    return {
        "ri_instructions": after["ri_instructions"] - before["ri_instructions"],
        "ri_cycles": after["ri_cycles"] - before["ri_cycles"],
        "ri_user_s": round(after["ri_user_s"] - before["ri_user_s"], 6),
        "ri_system_s": round(after["ri_system_s"] - before["ri_system_s"], 6),
        "ri_cpu_s": round(after["ri_cpu_s"] - before["ri_cpu_s"], 6),
        "ri_interrupt_wkups": after["ri_interrupt_wkups"] - before["ri_interrupt_wkups"],
        "ri_pkg_idle_wkups": after["ri_pkg_idle_wkups"] - before["ri_pkg_idle_wkups"],
        "ri_pageins": after["ri_pageins"] - before["ri_pageins"],
        "wall_s": round(after["wall_monotonic_s"] - before["wall_monotonic_s"], 6),
        "loadavg_start": before["loadavg"],
        "loadavg_end": after["loadavg"],
    }


def exact_lease_identity(run_dir: Path, *, min_start: int | None = None, require_live: bool = True) -> tuple[int, str]:
    """Bind run identity strictly to the slot lease, never to scraped log text."""
    lease = nw_mod.key_value_file(run_dir.parents[1] / "lease")
    raw = lease.get("emu_pid")
    start = lease.get("start")
    recorded_run = lease.get("rundir")
    if (
        not raw
        or not raw.isdigit()
        or not start
        or not start.isdigit()
        or recorded_run != str(run_dir)
    ):
        raise RuntimeError(f"slot lease lacks one exact PID/start/run identity: {lease}")
    emu_pid = int(raw)
    start_ts = int(start)
    if min_start is not None and start_ts < min_start:
        raise RuntimeError(f"stale slot lease start={start_ts} < invocation_start={min_start}")
    if require_live:
        try:
            os.kill(emu_pid, 0)
        except OSError as exc:
            raise RuntimeError(f"slot lease emu_pid={emu_pid} is not live: {exc}") from exc
    return emu_pid, f"{start_ts}:{run_dir.name}"


def build_identity_for(binary: Path) -> str:
    out = subprocess.check_output(
        [str(TOOLS / "core" / "build-identity"), str(binary)], text=True
    ).strip()
    token = out.split()[0]
    if not re.fullmatch(r"macho-loaded-v1:[0-9a-f]{64}", token):
        raise RuntimeError(f"invalid binary_build_id from build-identity: {out!r}")
    return token


def build_testout_disk(work: Path, app_bin: Path, *, app_name: str = "QdBaselineProbe") -> Path:
    tools = {name: shutil.which(name) for name in ("hformat", "hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    if not app_bin.is_file():
        raise FileNotFoundError(f"missing probe binary: {app_bin}")
    bare = work / "testout.hfs"
    wrapped = work / "testout.dsk"
    with bare.open("wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    fmt = subprocess.run(
        [str(tools["hformat"]), "-f", "-l", "TestOut", str(bare)],
        text=True,
        capture_output=True,
    )
    if fmt.returncode != 0:
        raise RuntimeError(f"hformat failed: {fmt.stdout}{fmt.stderr}")
    with bare.open("r+b") as fh:
        fh.write(b"LK")
    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(bare)], env=env, text=True, capture_output=True
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount failed: {mnt.stdout}{mnt.stderr}")
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-m", str(app_bin), f":{app_name}"],
            env=env,
            text=True,
            capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy -m failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    wrap = subprocess.run(
        [str(TOOLS / "sheep"), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True,
        capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    bare.unlink(missing_ok=True)
    return wrapped


def read_testout_journal(disk: Path, work: Path, *, journal_name: str = "qd_baseline.txt") -> str:
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    hfs_home = work / "hfs-read"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    out_txt = work / journal_name
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-r", f":{journal_name}", str(out_txt)],
            env=env,
            text=True,
            capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy {journal_name} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return out_txt.read_text(encoding="utf-8", errors="replace")


def rpc_display_resize(client: rpc.RpcClient, action: int, ticket: int, width: int, height: int) -> dict[str, Any]:
    frame = (
        struct.pack("!2i", rpc.RPC_MESSAGE_START, RPC_METHOD_DISPLAY_RESIZE)
        + struct.pack("!2i", rpc.RPC_TYPE_INT32, int(action))
        + struct.pack("!iI", rpc.RPC_TYPE_UINT32, int(ticket) & 0xFFFFFFFF)
        + struct.pack("!2i", rpc.RPC_TYPE_INT32, int(width))
        + struct.pack("!2i", rpc.RPC_TYPE_INT32, int(height))
        + struct.pack("!i", rpc.RPC_MESSAGE_END)
    )
    raw = client._invoke_string_frame(RPC_METHOD_DISPLAY_RESIZE, frame)
    return json.loads(raw)


def ensure_guest_mode(endpoint: Path, target_w: int, target_h: int, *, timeout: float = 45.0) -> dict[str, Any]:
    """Verify or switch the guest Display Manager mode to target_w x target_h x 32."""
    with rpc.RpcClient.connect(endpoint, timeout=5.0) as client:
        client._stream.settimeout(10.0)
        plan = rpc_display_resize(client, 4, 0, target_w, target_h)
        seq = int(plan["sequence"])
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and plan.get("phase") == "planning":
            time.sleep(0.2)
            plan = rpc_display_resize(client, 0, 0, 0, 0)
        if (
            plan.get("currentWidth") == target_w
            and plan.get("currentHeight") == target_h
            and plan.get("currentBits") == 32
        ):
            if plan.get("phase") == "ready":
                rpc_display_resize(client, 3, seq, 0, 0)
            return {"switched": False, "initial": plan, "final": plan}
        if plan.get("phase") != "ready":
            raise RuntimeError(f"display resize planning did not reach ready: {plan}")
        confirm = rpc_display_resize(client, 2, seq, target_w, target_h)
        state = confirm
        while time.monotonic() < deadline:
            if state.get("phase") in ("complete", "unchanged", "refused", "cancelled"):
                break
            time.sleep(0.25)
            state = rpc_display_resize(client, 0, 0, 0, 0)
        if state.get("phase") not in ("complete", "unchanged") or int(state.get("error", -1)) != 0:
            raise RuntimeError(f"display mode switch to {target_w}x{target_h} failed: {state}")
        # Wait briefly and re-query live current dimensions from the guest driver.
        time.sleep(1.5)
        verify = rpc_display_resize(client, 4, 0, target_w, target_h)
        vseq = int(verify["sequence"])
        while time.monotonic() < deadline and verify.get("phase") == "planning":
            time.sleep(0.2)
            verify = rpc_display_resize(client, 0, 0, 0, 0)
        if verify.get("phase") == "ready":
            rpc_display_resize(client, 3, vseq, 0, 0)
        if (
            verify.get("currentWidth") != target_w
            or verify.get("currentHeight") != target_h
            or verify.get("currentBits") != 32
        ):
            raise RuntimeError(
                f"guest mode verification mismatch after switch (wanted {target_w}x{target_h}x32): {verify}"
            )
        return {"switched": True, "initial": plan, "switch_terminal": state, "final": verify}


def parse_rpc_stats(raw: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for tok in raw.strip().split():
        if "=" not in tok:
            continue
        k, v = tok.split("=", 1)
        if v.isdigit():
            out[k] = int(v)
        else:
            out[k] = v
    return out


def delta_rpc_stats(before: dict[str, Any], after: dict[str, Any]) -> dict[str, Any]:
    keys = (
        "blocks",
        "present_frames",
        "system_reads",
        "system_writes",
        "exchange_reads",
        "exchange_writes",
        "optical_reads",
        "ati_hostdata_default_observed",
        "ati_hostdata_default_accepted",
        "ati_hostdata_default_rejected",
    )
    return {
        k: int(after[k]) - int(before[k])
        for k in keys
        if isinstance(before.get(k), int) and isinstance(after.get(k), int)
    }


def parse_boot_counters(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    m_rw = READY_WORK_RE.search(text)
    if m_rw:
        out["ready_work"] = {
            "blocks": int(m_rw.group(1)),
            "comp": int(m_rw.group(2)),
            "jNK": int(m_rw.group(3)),
            "jDR": int(m_rw.group(4)),
            "jRAM": int(m_rw.group(5)),
            "jARN": int(m_rw.group(6)),
            "j2i": int(m_rw.group(7)),
        }
    m_ri = READY_INSN_RE.search(text)
    if m_ri:
        out["ready_insn"] = {
            "instructions": int(m_ri.group(1)),
            "cycles": int(m_ri.group(2)),
            "exc": {
                "delivered_dec": int(m_ri.group(3)),
                "deferred_ee": int(m_ri.group(4)),
                "deferred_depth": int(m_ri.group(5)),
                "deferred_native": int(m_ri.group(6)),
                "delivered_sc": int(m_ri.group(7)),
                "delivered_program": int(m_ri.group(8)),
                "delivered_ext": int(m_ri.group(9)),
            },
        }
    m_rc = READY_CPU_RE.search(text)
    if m_rc:
        out["ready_cpu"] = {
            "cpu_s": float(m_rc.group(1)),
            "user_s": float(m_rc.group(2)),
            "sys_s": float(m_rc.group(3)),
            "wall_s": float(m_rc.group(4)),
        }
    ilookup: dict[str, dict[str, int]] = {"ready": {}, "exit": {}}
    for m in ILOOKUP_RE.finditer(text):
        ph = m.group(1)
        ilookup[ph]["rom_hits"] = int(m.group(3))
        ilookup[ph]["rom_ram_src_hits"] = int(m.group(4))
        ilookup[ph]["rom_miss_mask"] = int(m.group(6))
    for m in ILOOKUP_ARENA_RE.finditer(text):
        ph = m.group(1)
        ilookup[ph]["arena_bclr_hits"] = int(m.group(3))
        ilookup[ph]["arena_bclr_miss_mask"] = int(m.group(5))
        ilookup[ph]["arena_bcctr_hits"] = int(m.group(6))
        ilookup[ph]["arena_bcctr_miss_mask"] = int(m.group(8))
    for m in ILOOKUP_RAM_RE.finditer(text):
        ph = m.group(1)
        ilookup[ph]["ram_ir1_hits"] = int(m.group(3))
        ilookup[ph]["ram_miss_mask"] = int(m.group(5))
        ilookup[ph]["ram_ir0_hits"] = int(m.group(6))
    for ph in ("ready", "exit"):
        d = ilookup[ph]
        if d:
            d["total_hits"] = sum(
                d.get(k, 0)
                for k in (
                    "rom_hits",
                    "arena_bclr_hits",
                    "arena_bcctr_hits",
                    "ram_ir1_hits",
                    "ram_ir0_hits",
                )
            )
    out["ilookup"] = ilookup
    if ilookup["ready"] and ilookup["exit"]:
        out["ilookup_post_ready_delta"] = {
            k: ilookup["exit"].get(k, 0) - ilookup["ready"].get(k, 0)
            for k in (
                "rom_hits",
                "arena_bclr_hits",
                "arena_bcctr_hits",
                "ram_ir1_hits",
                "ram_ir0_hits",
                "total_hits",
            )
        }
    excs = list(EXC_EXIT_RE.finditer(text))
    if excs:
        m_ex = excs[-1]
        exit_exc = {
            "delivered_dec": int(m_ex.group(1)),
            "deferred_ee": int(m_ex.group(2)),
            "deferred_depth": int(m_ex.group(3)),
            "deferred_native": int(m_ex.group(4)),
            "delivered_sc": int(m_ex.group(5)),
            "delivered_program": int(m_ex.group(6)),
            "delivered_ext": int(m_ex.group(7) or 0),
        }
        out["exit_exc"] = exit_exc
        if "ready_insn" in out:
            r_exc = out["ready_insn"]["exc"]
            out["post_ready_exc"] = {
                k: exit_exc[k] - r_exc.get(k, 0) for k in exit_exc
            }
    pm4s = list(ATI_PM4_RE.finditer(text))
    if pm4s:
        mp = pm4s[-1]
        out["ati_pm4"] = {
            "generation": int(mp.group(1)),
            "launches": int(mp.group(2)),
            "gart_fail": int(mp.group(3)),
            "malformed": int(mp.group(4)),
        }
    a2ds = list(ATI_2D_RE.finditer(text))
    if a2ds:
        m2 = a2ds[-1]
        out["ati_2d"] = {
            "generation": int(m2.group(1)),
            "total_rejected": int(m2.group(2)),
            "dropped": int(m2.group(4)),
            "general": int(m2.group(5)),
            "paint_acc": int(m2.group(6)),
            "paint_rej": int(m2.group(7)),
            "copy_acc": int(m2.group(8)),
            "copy_rej": int(m2.group(9)),
            "blit92_acc": int(m2.group(10)),
            "blit92_rej": int(m2.group(11)),
            "type0_trigger_acc": int(m2.group(12)),
            "type0_trigger_rej": int(m2.group(13)),
            "hostdata_general_acc": int(m2.group(14)),
            "raster_paint_acc": int(m2.group(15)),
            "raster_hostdata_acc": int(m2.group(16)),
            "paint_multi_acc": int(m2.group(17)),
            "paint_multi_rej": int(m2.group(18)),
        }
    return out


def dserr_transitions(samples: list[str]) -> list[str]:
    seq: list[str] = []
    for s in samples:
        if not seq or seq[-1] != s:
            seq.append(s)
    return seq


def parse_qd_journal(journal: str, *, expected_w: int, expected_h: int, arm: str) -> dict[str, Any]:
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    for ln in lines:
        if ln.startswith("FAIL ") or "interrupted" in ln:
            raise RuntimeError(f"QdBaselineProbe journal reported failure: {ln}")
    mode_m = re.search(
        r"^INFO MODE depth=(\d+) mode=(\d+)x(\d+) rowBytes=(\d+) baseAddr=(0x[0-9a-fA-F]+) gdRefNum=(-?\d+)$",
        journal,
        re.M,
    )
    if not mode_m:
        raise RuntimeError(f"QdBaselineProbe journal missing INFO MODE line:\n{journal}")
    depth = int(mode_m.group(1))
    mw = int(mode_m.group(2))
    mh = int(mode_m.group(3))
    row_bytes = int(mode_m.group(4))
    base_addr = mode_m.group(5).lower()
    base_int = int(base_addr, 16)
    gd_refnum = int(mode_m.group(6))
    if depth != 32 or mw != expected_w or mh != expected_h:
        raise RuntimeError(
            f"QdBaselineProbe guest mode {mw}x{mh}x{depth} != expected {expected_w}x{expected_h}x32"
        )
    if row_bytes < expected_w * 4:
        raise RuntimeError(f"QdBaselineProbe rowBytes={row_bytes} < {expected_w * 4}")
    if arm == "standard" and base_int != 0x81000000:
        raise RuntimeError(f"Standard Display expected baseAddr=0x81000000, got {base_addr}")
    if arm == "rage128" and base_int == 0x81000000:
        raise RuntimeError("Rage 128 Pro unexpectedly mapped Standard Display baseAddr 0x81000000")
    if "PASS NEG_CONTROL " not in journal:
        raise RuntimeError("QdBaselineProbe missing PASS NEG_CONTROL receipt")
    fill_batch_ticks: list[int] = []
    fill_batch_ops: list[int] = []
    copy_batch_ticks: list[int] = []
    copy_batch_ops: list[int] = []
    for idx in range(1, 5):
        fm = re.findall(
            rf"^PASS FILL_BATCH_{idx} pairs=(\d+) fills=(\d+) ticks=(\d+) pixels=(pass|fail)$",
            journal,
            re.M,
        )
        if len(fm) != 1 or fm[0][3] != "pass":
            raise RuntimeError(f"QdBaselineProbe missing or invalid FILL_BATCH_{idx} PASS receipt")
        fill_batch_ops.append(int(fm[0][1]))
        fill_batch_ticks.append(int(fm[0][2]))
        cm = re.findall(
            rf"^PASS COPYBITS_BATCH_{idx} ops=(\d+) ticks=(\d+) pixels=(pass|fail)$",
            journal,
            re.M,
        )
        if len(cm) != 1 or cm[0][2] != "pass":
            raise RuntimeError(f"QdBaselineProbe missing or invalid COPYBITS_BATCH_{idx} PASS receipt")
        copy_batch_ops.append(int(cm[0][0]))
        copy_batch_ticks.append(int(cm[0][1]))
    sum_m = re.search(
        r"^SUMMARY probe=pass depth=32 mode=\d+x\d+ fill_ops=(\d+) fill_ticks=(\d+) "
        r"copy_ops=(\d+) copy_ticks=(\d+)$",
        journal,
        re.M,
    )
    if not sum_m:
        raise RuntimeError(f"QdBaselineProbe missing SUMMARY probe=pass:\n{journal}")
    if "PASS HANDSHAKE start=g done=title quit=q" not in journal:
        raise RuntimeError(f"QdBaselineProbe missing PASS HANDSHAKE receipt:\n{journal}")
    fill_ops = int(sum_m.group(1))
    fill_ticks = int(sum_m.group(2))
    copy_ops = int(sum_m.group(3))
    copy_ticks = int(sum_m.group(4))
    if (
        sum(fill_batch_ops) != fill_ops
        or sum(fill_batch_ticks) != fill_ticks
        or sum(copy_batch_ops) != copy_ops
        or sum(copy_batch_ticks) != copy_ticks
    ):
        raise RuntimeError(
            "QdBaselineProbe batch totals disagree with SUMMARY: "
            f"fill_ops={sum(fill_batch_ops)}/{fill_ops} fill_ticks={sum(fill_batch_ticks)}/{fill_ticks} "
            f"copy_ops={sum(copy_batch_ops)}/{copy_ops} copy_ticks={sum(copy_batch_ticks)}/{copy_ticks}"
        )
    return {
        "depth": depth,
        "mode": f"{mw}x{mh}",
        "row_bytes": row_bytes,
        "base_addr": base_addr,
        "gd_refnum": gd_refnum,
        "fill_ops": fill_ops,
        "fill_ticks": fill_ticks,
        "copy_ops": copy_ops,
        "copy_ticks": copy_ticks,
        "total_ticks": fill_ticks + copy_ticks,
        "fill_batch_ticks": fill_batch_ticks,
        "copy_batch_ticks": copy_batch_ticks,
        "fill_batch_ops": fill_batch_ops,
        "copy_batch_ops": copy_batch_ops,
        "fill_batch_timing": summarize_metric([float(t) for t in fill_batch_ticks]),
        "copy_batch_timing": summarize_metric([float(t) for t in copy_batch_ticks]),
        "pixel_checks": {
            "neg_control": True,
            "fill_batches_passed": len(fill_batch_ticks),
            "copy_batches_passed": len(copy_batch_ticks),
            "all_passed": True,
        },
    }


def _image_sha256(path: Path) -> tuple[str, tuple[int, int]]:
    with Image.open(path) as img:
        rgb = img.convert("RGB")
        return hashlib.sha256(rgb.tobytes()).hexdigest(), rgb.size


def _extract_vscroll_value(win: Any) -> int | None:
    for item in getattr(win, "items", ()) or ():
        live = getattr(item, "live", None) or {}
        if isinstance(live, dict):
            rect = live.get("rect") or {}
            if isinstance(rect, dict):
                w = int(rect.get("right", 0)) - int(rect.get("left", 0))
                h = int(rect.get("bottom", 0)) - int(rect.get("top", 0))
                if 10 <= w <= 24 and h >= 60 and "value" in live:
                    return int(live["value"])
        val = getattr(item, "value", None)
        rect_obj = getattr(item, "rect", None)
        if val is not None and rect_obj is not None:
            w = int(rect_obj.right) - int(rect_obj.left)
            h = int(rect_obj.bottom) - int(rect_obj.top)
            if 10 <= w <= 24 and h >= 60:
                return int(val)
    return None


def _safe_copy_artifacts(guest: Any, slot_run_dir: Path | None, run_dir: Path) -> None:
    """Copy slot artifacts safely even if another tenant re-acquires the slot right after exit."""
    try:
        guest.runner.copy_artifacts(run_dir)
        return
    except Exception:
        if slot_run_dir is None or not slot_run_dir.is_dir():
            raise
        lease = getattr(guest, "lease_identity", None)
        launch_path = slot_run_dir / "launch"
        if lease is None or not launch_path.is_file():
            raise
        launch_fields = nw_mod.key_value_file(launch_path)
        if launch_fields.get("label") != lease.label:
            raise
        for name in ("boot.log", "launch", "prefs", "jit_diag.log", "host-conditions"):
            src = slot_run_dir / name
            if src.is_file():
                shutil.copyfile(src, run_dir / name)


def _terminate_own_slot_if_live(guest: Any, min_start: int) -> None:
    """Ensure ss-slot-boot.sh wrapper exits cleanly if a run aborts before powerdown."""
    try:
        lease = getattr(guest, "lease_identity", None)
        if lease is None or lease.run_dir is None:
            return
        exact_lease_identity(lease.run_dir, min_start=min_start, require_live=True)
        wpid = int(lease.wrapper_pid)
        if wpid > 1:
            os.kill(wpid, signal.SIGTERM)
            time.sleep(0.5)
    except Exception:
        pass


def run_finder_workload(driver: UiDriver, console: Any, run_dir: Path, target_w: int, target_h: int) -> dict[str, Any]:
    """Drive a fixed Finder scroll, window-drag, and exposed-redraw sequence."""
    snap0 = finder.open_path(
        driver,
        ("untitled", "System Folder"),
        focus_desktop=True,
        timeout=35.0,
        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
    )
    win0 = finder.effective_front_window(snap0)
    if win0 is None or win0.title != "System Folder":
        raise RuntimeError(f"expected 'System Folder' frontmost, got {win0}")
    cb0 = win0.content_bounds
    sb0 = win0.struct_bounds

    full_before = run_dir / "finder-01-open.png"
    console.capture(str(full_before))
    _, cap_size = _image_sha256(full_before)
    if cap_size != (target_w, target_h):
        raise RuntimeError(f"console framebuffer size {cap_size} != ({target_w}, {target_h})")

    crop_w = max(48, min(cb0.right - cb0.left - 36, target_w - cb0.left - 24))
    crop_h = max(48, min(cb0.bottom - cb0.top - 36, target_h - cb0.top - 24))
    crop_x = max(0, cb0.left + 12)
    crop_y = max(0, cb0.top + 12)
    crop_pre = run_dir / "finder-crop-pre-scroll.png"
    console.capture_region(str(crop_pre), crop_x, crop_y, crop_w, crop_h)
    pre_hash, _ = _image_sha256(crop_pre)

    # Fixed two-pass type-to-select scroll sweep across distant System Folder items
    # while System Folder is freshly opened and guaranteed to own keyboard focus.
    prefixes = ("App", "Tex", "Con", "Ext", "Pre", "Sys", "Fon")
    for _ in range(2):
        for prefix in prefixes:
            driver.key("esc")
            driver.type_text(prefix, delay=0.04)
            time.sleep(0.22)
    # Reset scroll position back to the top item ('Appearance' / 'Apple Menu Items')
    # before testing scrollbar trough clicks.
    driver.key("esc")
    driver.type_text("App", delay=0.04)
    time.sleep(0.4)
    snap_top = driver.wait_for_window(title="System Folder", timeout=10.0)
    win_top = finder.effective_front_window(snap_top)
    vscroll_top = _extract_vscroll_value(win_top)
    crop_top = run_dir / "finder-crop-top-reset.png"
    console.capture_region(str(crop_top), crop_x, crop_y, crop_w, crop_h)
    top_hash, _ = _image_sha256(crop_top)

    # Vertical scrollbar trough clicks (page-down then page-up) using the 3.0s
    # NewWorld ADB relative-pointer convergence bound (AGENT-API.md).
    # Geometry in Platinum System Folder window:
    #   [cb0.top .. cb0.top+21]         status header ("35 items...")
    #   [cb0.top+22 .. cb0.bottom-48]   scrollbar thumb + page trough
    #   [cb0.bottom-47 .. cb0.bottom-16] stacked Up/Down scroll arrows
    #   [cb0.bottom-15 .. cb0.bottom]   grow box
    sb_x = min(target_w - 8, max(16, cb0.right - 8))
    sb_pagedown_y = min(target_h - 48, max(cb0.top + 80, cb0.bottom - 62))
    sb_pageup_y = min(target_h - 48, max(28, cb0.top + 36))
    driver.click_when_converged(sb_x, sb_pagedown_y, settle=3.0)
    time.sleep(0.4)
    snap_mid = driver.wait_for_window(title="System Folder", timeout=10.0)
    win_mid = finder.effective_front_window(snap_mid)
    vscroll_mid = _extract_vscroll_value(win_mid)
    crop_mid = run_dir / "finder-crop-mid-scroll.png"
    console.capture_region(str(crop_mid), crop_x, crop_y, crop_w, crop_h)
    mid_hash, _ = _image_sha256(crop_mid)
    driver.click_when_converged(sb_x, sb_pageup_y, settle=3.0)
    time.sleep(0.4)

    # Title-bar window drag across the Finder desktop and back (3.0s settle).
    tx = max(32, min(target_w - 48, (cb0.left + cb0.right) // 2))
    ty = max(24, min(target_h - 48, (sb0.top + cb0.top) // 2))
    dx = 56 if (sb0.right + 56 < target_w - 8) else -56
    dy = 36 if (sb0.bottom + 36 < target_h - 40) else -36
    console.held_drag(tx, ty, tx + dx, ty + dy, settle=3.0, hold=0.35)
    time.sleep(0.4)
    snap1 = driver.wait_for_window(title="System Folder", timeout=10.0)
    win1 = finder.effective_front_window(snap1)
    if win1 is None or win1.title != "System Folder":
        raise RuntimeError(f"lost 'System Folder' after drag: {win1}")
    cb1 = win1.content_bounds
    actual_dx = cb1.left - cb0.left
    actual_dy = cb1.top - cb0.top
    if actual_dx == 0 and actual_dy == 0:
        raise RuntimeError(
            f"Finder window drag produced zero movement from ({cb0.left},{cb0.top})"
        )
    console.held_drag(tx + actual_dx, ty + actual_dy, tx, ty, settle=3.0, hold=0.35)
    time.sleep(0.4)
    snap2 = driver.wait_for_window(title="System Folder", timeout=10.0)
    win2 = finder.effective_front_window(snap2)
    if win2 is None or win2.title != "System Folder":
        raise RuntimeError(f"lost 'System Folder' after return drag: {win2}")
    cb2 = win2.content_bounds

    # Open 'Extensions' folder to force large icon-grid layout, then close all
    # open Finder document windows ('Extensions', 'System Folder', 'untitled').
    finder.open_folder(
        driver,
        "Extensions",
        parent_title="System Folder",
        timeout=25.0,
    )
    console.capture(str(run_dir / "finder-02-extensions.png"))
    finder.close_to_desktop(driver, timeout=30.0)

    return {
        "canvas_size": list(cap_size),
        "initial_content_bounds": [cb0.left, cb0.top, cb0.right, cb0.bottom],
        "dragged_content_bounds": [cb1.left, cb1.top, cb1.right, cb1.bottom],
        "restored_content_bounds": [cb2.left, cb2.top, cb2.right, cb2.bottom],
        "drag_delta": [actual_dx, actual_dy],
        "vscroll_top": vscroll_top,
        "vscroll_mid": vscroll_mid,
        "scroll_changed_pixels": top_hash != mid_hash,
        "pre_scroll_crop_sha256": pre_hash,
        "top_reset_crop_sha256": top_hash,
        "mid_scroll_crop_sha256": mid_hash,
        "selection_sweeps": len(prefixes) * 2,
        "closed_to_desktop": True,
    }


def prepare_vm_off_seed(source: Path, seed_dest: Path, work_dir: Path) -> dict[str, Any]:
    """Create a private VM-off seed clone via the guest Memory control panel."""
    from run_newworld_virtual_memory import memory_vm_controls

    work_dir.mkdir(parents=True, exist_ok=True)
    seed_dest.parent.mkdir(parents=True, exist_ok=True)
    if os.path.exists(seed_dest) and os.path.samefile(source, seed_dest):
        raise ValueError("VM-off seed destination must not alias source disk")
    extra_env = {
        **STANDARD_DISPLAY_ENV,
        "NS_OPENGL_SPIKE": "0",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_UI_AUTH": "1",
        "NS_TERM_DUMP": "1",
    }
    seed_start = int(time.time()) - 2
    seed_shutdown_done = False
    with GuestSession(
        source,
        work_dir / "ui",
        profile=PROFILE,
        clone_dest=seed_dest,
        extra_env=extra_env,
        native=native_nvram.launch_inputs("off"),
        foreground_qualified=True,
        admission_mode="shared",
        timeout=240,
        emulator_args=("--ether", "slirp", "--screen", "win/640/480"),
    ) as guest:
        try:
            if not wait_for_desktop(guest.guard, 120.0):
                raise RuntimeError("VM-off seed boot did not reach Finder desktop")
            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=work_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver,
                ("untitled", "System Folder", "Control Panels"),
                focus_desktop=True,
                timeout=45.0,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            finder.dispatch_open(
                driver, "Memory", parent_title="Control Panels",
                select_settle=0.6,
            )

            def _controls(snap):
                try:
                    return memory_vm_controls(snap)
                except AssertionError:
                    return None

            before_snap = driver.wait_for(
                lambda s: _controls(s) is not None, step="memory-controls", timeout=35.0
            )
            before = _controls(before_snap)
            assert before is not None
            after = before
            if before.get("requestedOn"):
                click_pt = tuple(before["off"]["clickPoint"])
                for _attempt in range(4):
                    uidump.sync_guest_geometry(console, before_snap)
                    driver.click_when_converged(*click_pt, settle=3.0)
                    time.sleep(1.0)
                    try:
                        after_snap = driver.wait_for(
                            lambda s: (_controls(s) or {}).get("requestedOff") is True,
                            step="vm-off-selected",
                            timeout=10.0,
                        )
                        after = _controls(after_snap)
                        break
                    except waits.WaitTimeoutError:
                        continue
                else:
                    raise RuntimeError(f"Memory VM Off radio did not converge; before={before}")
            driver.key("super-w")
            driver.wait_for(finder.is_finder_owner, step="finder-after-memory", timeout=25.0)
            finder.close_to_desktop(driver, timeout=25.0)
            shutdown = guest.shutdown(timeout=90.0)
            seed_shutdown_done = True
            if shutdown["exit_code"] != 0 or not shutdown["powerdown"]:
                raise RuntimeError(f"VM-off seed shutdown failed: {shutdown}")
        finally:
            guest.runner.copy_artifacts(work_dir)
            if not seed_shutdown_done:
                _terminate_own_slot_if_live(guest, seed_start)
    seed_sha = file_sha256(seed_dest)
    receipt = {
        "source": str(source),
        "seed": str(seed_dest),
        "seed_sha256": seed_sha,
        "memory_before": before,
        "memory_after": after,
        "shutdown": shutdown,
    }
    (work_dir / "vm-off-seed-receipt.json").write_text(
        json.dumps(receipt, indent=2, sort_keys=True) + "\n"
    )
    return receipt


def run_single_arm(args: argparse.Namespace) -> int:
    target_w, target_h = (int(x) for x in args.mode.split("x"))
    run_dir = args.artifacts_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())

    if args.vm == "off-guest":
        if args.vm_off_seed is None or not args.vm_off_seed.is_file():
            raise RuntimeError("--vm off-guest requires an existing --vm-off-seed disk")
        boot_source = args.vm_off_seed.resolve()
        vm_env_val = "0"
        expect_policy = vm_policy.GUEST_CONTROLLED
        disk_asks_vm = False
    elif args.vm == "off-hybrid":
        boot_source = args.system.resolve()
        vm_env_val = "1"
        expect_policy = vm_policy.HYBRID
        disk_asks_vm = True
    else:
        boot_source = args.system.resolve()
        vm_env_val = "0"
        expect_policy = vm_policy.GUEST_CONTROLLED
        disk_asks_vm = True

    exchange_disk: Path | None = None
    if args.workload == "quickdraw":
        exchange_disk = build_testout_disk(
            run_dir, args.probe_bin.resolve(), app_name="QdBaselineProbe"
        )

    extra_env: dict[str, str] = {
        **(STANDARD_DISPLAY_ENV if args.single_arm == "standard" else {}),
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_READY_CPU": "1",
        "NS_TERM_DUMP": "1",
        "NS_JIT_PHASE_LEDGER": "1",
        "NS_RTC_EPOCH": os.environ.get("NS_RTC_EPOCH", "3879871200"),
        "NS_M18_GUEST_VM_OFF": vm_env_val,
    }
    if exchange_disk is not None:
        # On VM-off boots, wait 12s after startup mount so TestOut does not
        # collide with early Sound Manager ('aaud') extension init; keep 2s on
        # VM-on to preserve exact VM-on [BOOT-SIG] parity.
        extra_env.update(
            {
                "NS_M18_DISK_CLASSIC": "1",
                "NS_M18_DISK_CLASSIC_DELAY": "2" if args.vm == "on" else "12",
                "NS_M18_DISK_CLASSIC_IMAGE": str(exchange_disk),
            }
        )

    record: dict[str, Any] = {
        "schema_version": 1,
        "profile": PROFILE,
        "arm": args.single_arm,
        "workload": args.workload,
        "requested_mode": f"{target_w}x{target_h}x32",
        "vm_mode": args.vm,
        "boot_source": str(boot_source),
        "verdict": "UNMEASURED",
    }

    try:
        shutdown_completed = False
        slot_run_dir: Path | None = None
        with GuestSession(
            boot_source,
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=extra_env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            admission_mode="shared",
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", f"win/{target_w}/{target_h}"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                emu_pid, lease_token = exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = build_identity_for(binary_path)
                record["exact_lease_identity"] = {
                    "emu_pid": emu_pid,
                    "token": lease_token,
                    "lease": guest.lease_identity.to_dict(),
                }

                ready_timeout = 160.0 if args.vm == "on" else 75.0
                if not wait_for_desktop(guest.guard, ready_timeout):
                    raise RuntimeError(
                        f"Finder desktop readiness was not observed within {ready_timeout:.0f}s"
                    )
                time.sleep(3.0)

                log_ready = guest.log_text()
                endpoint = rpc.socket_path_from_log(log_ready)
                if endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")

                # Verify or switch guest mode BEFORE attaching console or starting phase counters.
                record["mode_setup"] = ensure_guest_mode(endpoint, target_w, target_h)

                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )

                ready_ticks = 0
                done_ticks = 0
                if args.workload == "quickdraw":
                    mount_deadline = time.monotonic() + 40.0
                    while time.monotonic() < mount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("TestOut exchange disk did not mount within 40s")
                    # Navigate to TestOut, then launch QdBaselineProbe via Control-Strip-aware
                    # finder.open_app (select_settle=2.0s) and require foreground
                    # 'QD Baseline Ready' BEFORE opening the measured QuickDraw phase window.
                    finder.open_path(
                        driver,
                        ("TestOut",),
                        focus_desktop=True,
                        timeout=35.0,
                        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    )
                    launch_offset = len(guest.log_text())
                    for launch_try in range(2):
                        try:
                            finder.open_app(
                                driver,
                                "QdBaselineProbe",
                                parent_title="TestOut",
                                window_title="QD Baseline Ready",
                                timeout=35.0,
                            )
                            break
                        except finder.FinderOpenError:
                            if launch_try == 1:
                                raise
                            driver.key("ret")
                            time.sleep(0.5)
                            driver.key("esc")
                            time.sleep(0.4)

                    ready_deadline = time.monotonic() + 15.0
                    ready_match = None
                    while time.monotonic() < ready_deadline:
                        ready_match = QD_READY_RE.search(guest.log_text()[launch_offset:])
                        if ready_match is not None:
                            break
                        time.sleep(0.05)
                    if ready_match is None:
                        raise RuntimeError(
                            "QdBaselineProbe did not emit [APP] 'QD Baseline Ready' within 15s"
                        )
                    ready_ticks = int(ready_match.group(1))
                    time.sleep(0.15)

                # Bracket the measured workload phase with RPC ledger + proc_pid_rusage.
                with rpc.RpcClient.connect(endpoint, timeout=5.0) as pclient:
                    stats_before = parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))
                    phase_start_stats = phase_profile.request_and_wait(
                        pclient, phase_profile.PROFILE_START, "active"
                    )
                    rusage_before = sample_pid_rusage(emu_pid)

                    if args.workload == "quickdraw":
                        phase_offset = len(guest.log_text())
                        done_deadline = time.monotonic() + 30.0
                        last_send = 0.0
                        done_match = None
                        while time.monotonic() < done_deadline:
                            slice_text = guest.log_text()[phase_offset:]
                            done_match = QD_DONE_RE.search(slice_text)
                            if done_match is not None:
                                break
                            now = time.monotonic()
                            if (
                                (now - last_send) >= 2.0
                                and QD_RUNNING_RE.search(slice_text) is None
                            ):
                                driver.type_text("g", delay=0.02)
                                last_send = now
                            time.sleep(0.01)
                        if done_match is None:
                            raise RuntimeError(
                                "QdBaselineProbe did not emit foreground 'QD Baseline Done' within 30s"
                            )
                        if done_match.group(1) != "QD Baseline Done":
                            raise RuntimeError(
                                f"QdBaselineProbe reported in-band failure title: {done_match.group(1)!r}"
                            )
                        done_ticks = int(done_match.group(2))
                    else:
                        record["finder_workload"] = run_finder_workload(
                            driver, console, run_dir, target_w, target_h
                        )

                    rusage_after = sample_pid_rusage(emu_pid)
                    phase_stop_stats = phase_profile.request_and_wait(
                        pclient, phase_profile.PROFILE_STOP, "frozen"
                    )
                    frozen_phase = json.loads(phase_profile.read_frozen_profile(pclient))
                    stats_after = parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))

                if args.workload == "quickdraw":
                    console.capture(str(run_dir / "quickdraw-post.png"))
                    _, qd_cap_size = _image_sha256(run_dir / "quickdraw-post.png")
                    if qd_cap_size != (target_w, target_h):
                        raise RuntimeError(
                            f"console size after QuickDraw {qd_cap_size} != ({target_w}, {target_h})"
                        )
                    quit_offset = len(guest.log_text())
                    quit_deadline = time.monotonic() + 15.0
                    last_quit_send = 0.0
                    finder_match = None
                    while time.monotonic() < quit_deadline:
                        finder_match = FINDER_RETURN_RE.search(guest.log_text()[quit_offset:])
                        if finder_match is not None:
                            break
                        now = time.monotonic()
                        if (now - last_quit_send) >= 2.0:
                            driver.type_text("q", delay=0.02)
                            last_quit_send = now
                        time.sleep(0.05)
                    if finder_match is None:
                        raise RuntimeError(
                            "QdBaselineProbe did not return foreground ownership to Finder within 15s"
                        )
                    record["probe_focus"] = {
                        "saw_probe_front": True,
                        "saw_probe_ready": True,
                        "saw_probe_done": True,
                        "returned_finder_event": True,
                        "ready_ticks": ready_ticks,
                        "done_ticks": done_ticks,
                        "finder_return_ticks": int(finder_match.group(1)),
                        "guest_phase_ticks": done_ticks - ready_ticks,
                    }
                    finder.close_to_desktop(driver, timeout=20.0)

                record["phase_rusage"] = delta_rusage(rusage_before, rusage_after)
                record["pre_shutdown_rusage"] = sample_pid_rusage(emu_pid)
                record["phase_rpc_stats_delta"] = delta_rpc_stats(stats_before, stats_after)
                record["phase_ledger"] = {
                    "start_stats": phase_start_stats,
                    "stop_stats": phase_stop_stats,
                    "state": frozen_phase.get("state"),
                    "coverage": frozen_phase.get("coverage"),
                    "elapsedSeconds": frozen_phase.get("elapsedSeconds"),
                    "generationStable": frozen_phase.get("generationStable"),
                    "jitWork": frozen_phase.get("jitWork"),
                }
                (run_dir / "jit-phase-ledger.json").write_text(
                    json.dumps(frozen_phase, indent=2, sort_keys=True) + "\n"
                )

                # Re-verify exact lease identity before requesting authentic guest shutdown.
                exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
                shutdown_completed = True
                record["shutdown"] = shutdown
            finally:
                _safe_copy_artifacts(guest, slot_run_dir, run_dir)
                if not shutdown_completed:
                    _terminate_own_slot_if_live(guest, invocation_start)
    finally:
        if not args.keep_clones:
            clone_disk.unlink(missing_ok=True)

    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch_fields = nw_mod.key_value_file(run_dir / "launch")
    record["launch_binary_build_id"] = launch_fields.get("binary_build_id")
    record["boot_sig"] = launch_fields.get("boot_sig")

    if record["launch_binary_build_id"] != record["binary_build_id"]:
        raise RuntimeError(
            f"launch binary_build_id {record['launch_binary_build_id']} != {record['binary_build_id']}"
        )

    arch_m = ARCH_FINAL_RE.findall(boot_log)
    if not arch_m or not SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing v02.28 Coherent Memory or osVersion=0x0922 boot witness")

    vm_ev = vm_policy.read(boot_log)
    vm_fails = vm_policy.policy_failures(
        boot_log, expect=expect_policy, disk_asks_for_vm=disk_asks_vm
    )
    record["vm_policy"] = vm_ev.to_dict()
    if vm_fails:
        raise RuntimeError(f"VM policy verification failed: {vm_fails}")

    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = {
        **dserr.to_dict(),
        "samples_count": len(dserr.samples),
        "transitions": dserr_transitions(dserr.samples),
    }
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest error or crash detected: dserr={record['dserr']}")

    fp = fast_path.receipts(boot_log, runner="display-baseline")
    ss_fp_out = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
    ).strip()
    record["fastpath"] = {**fp, "ss_fastpath_cli": ss_fp_out}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path was not LIVE: {fp}")

    counters = parse_boot_counters(boot_log)
    record["counters"] = counters

    if args.single_arm == "standard":
        m_std = STANDARD_SCANOUT_RE.search(boot_log)
        if not m_std:
            raise RuntimeError("Standard Display [M11-FB] scanout witness missing")
        if RAGE_IDENTITY_RE.search(boot_log) or "ati_pm4" in counters:
            raise RuntimeError("Standard Display run unexpectedly activated ATI Rage 128")
        record["adapter_witness"] = {"kind": "standard-m11-fb", "line": m_std.group(0)}
    else:
        m_ati = RAGE_IDENTITY_RE.search(boot_log)
        pm4 = counters.get("ati_pm4")
        a2d = counters.get("ati_2d")
        if not m_ati or not pm4 or not a2d:
            raise RuntimeError("Rage 128 Pro identity/PM4/2D witnesses missing from boot.log")
        if pm4["launches"] <= 0 or pm4["gart_fail"] != 0 or pm4["malformed"] != 0:
            raise RuntimeError(f"Rage 128 PM4 error or zero launches: {pm4}")
        acc_2d = (
            a2d["paint_acc"]
            + a2d["copy_acc"]
            + a2d["blit92_acc"]
            + a2d["paint_multi_acc"]
            + a2d["hostdata_general_acc"]
        )
        if acc_2d <= 0 or a2d["total_rejected"] != 0:
            raise RuntimeError(f"Rage 128 2D acceleration inactive or had rejects: {a2d}")
        record["adapter_witness"] = {
            "kind": "ati-rage128ps-ndrv",
            "line": m_ati.group(0),
            "pm4_launches": pm4["launches"],
            "accepted_2d_ops": acc_2d,
        }

    if exchange_disk is not None:
        journal = read_testout_journal(exchange_disk, run_dir)
        (run_dir / "qd_baseline.txt").write_text(journal)
        record["quickdraw_probe"] = parse_qd_journal(
            journal, expected_w=target_w, expected_h=target_h, arm=args.single_arm
        )
        if not args.keep_clones:
            exchange_disk.unlink(missing_ok=True)

    sd = record["shutdown"]
    clean_sd = (
        sd.get("exit_code") == 0
        and bool(sd.get("powerdown"))
        and observe.saw_clean_shutdown(boot_log)
    )
    record["clean_shutdown"] = clean_sd
    if not clean_sd:
        raise RuntimeError(f"guest did not complete authentic clean shutdown: {sd}")

    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(
        f"PASS [{args.single_arm} {args.workload} {args.mode} vm={args.vm}]: "
        f"phase_insns={record['phase_rusage']['ri_instructions']:,} "
        f"total_insns={record['pre_shutdown_rusage']['ri_instructions']:,} "
        f"post_ready_ilookup={counters.get('ilookup_post_ready_delta', {}).get('total_hits', 0):,} "
        f"fastpath={fp.get('jitFastPathState')} dserr={dserr.status}",
        flush=True,
    )
    return 0


def _metric_values(runs: list[dict[str, Any]], getter) -> list[float]:
    vals: list[float] = []
    for r in runs:
        v = getter(r)
        if isinstance(v, (int, float)) and not isinstance(v, bool):
            vals.append(float(v))
    return vals


def summarize_metric(vals: list[float]) -> dict[str, Any] | None:
    if not vals:
        return None
    mean = statistics.fmean(vals)
    median = statistics.median(vals)
    mad = statistics.median([abs(v - median) for v in vals])
    mad_pct = (mad / abs(median) * 100.0) if median else 0.0
    vmin = min(vals)
    vmax = max(vals)
    stdev = statistics.stdev(vals) if len(vals) >= 2 else 0.0
    cv_pct = (stdev / mean * 100.0) if mean else 0.0
    range_pct = ((vmax - vmin) / mean * 100.0) if mean else 0.0
    return {
        "n": len(vals),
        "values": vals,
        "mean": round(mean, 3),
        "median": round(median, 3),
        "mad": round(mad, 3),
        "mad_pct": round(mad_pct, 3),
        "min": round(vmin, 3),
        "max": round(vmax, 3),
        "stdev": round(stdev, 3),
        "cv_pct": round(cv_pct, 3),
        "range_pct": round(range_pct, 3),
    }


def run_interleaved_campaign(args: argparse.Namespace) -> int:
    out_dir = args.artifacts_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    binary = (SHEEPSHAVER / "src" / "Unix" / "SheepShaver").resolve()
    if not binary.is_file():
        raise FileNotFoundError(f"missing emulator binary: {binary}")
    expected_build_id = build_identity_for(binary)
    expected_sha256 = file_sha256(binary)

    vm_seed = args.vm_off_seed
    if args.vm == "off-guest":
        if vm_seed is None:
            vm_seed = out_dir / "vm-off-seed" / "vm-off-seed.dsk"
        vm_seed = vm_seed.resolve()
        if not vm_seed.is_file():
            if not args.prepare_vm_off_seed:
                raise RuntimeError(
                    f"--vm off-guest requires --vm-off-seed ({vm_seed}) or --prepare-vm-off-seed"
                )
            print(f"=== Preparing private VM-off seed at {vm_seed} ===", flush=True)
            prepare_vm_off_seed(args.system.resolve(), vm_seed, vm_seed.parent / "prepare-run")

    schedule_tokens = [tok.strip().upper() for tok in args.schedule.split(",") if tok.strip()]
    if not schedule_tokens or any(tok not in ("C", "T") for tok in schedule_tokens):
        raise ValueError(f"--schedule must be comma-separated C/T tokens, got {args.schedule!r}")
    arm_map = {"C": "standard", "T": "rage128"}

    runs_by_arm: dict[str, list[dict[str, Any]]] = {"standard": [], "rage128": []}
    all_runs: list[dict[str, Any]] = []
    stalled_boot_attempts: list[dict[str, Any]] = []

    for idx, tok in enumerate(schedule_tokens, 1):
        if build_identity_for(binary) != expected_build_id or file_sha256(binary) != expected_sha256:
            raise RuntimeError(f"emulator binary changed mid-campaign before slot {idx}")
        arm = arm_map[tok]
        step_dir = out_dir / f"run-{idx:02d}-{tok}-{arm}"
        if args.resume and (step_dir / "result.json").is_file():
            existing = json.loads((step_dir / "result.json").read_text())
            if (
                existing.get("verdict") == "PASS"
                and existing.get("binary_build_id") == expected_build_id
            ):
                print(
                    f"\n=== [{idx}/{len(schedule_tokens)}] reusing PASS {step_dir.name} ===",
                    flush=True,
                )
                runs_by_arm[arm].append(existing)
                all_runs.append(existing)
                continue
        if step_dir.exists():
            shutil.rmtree(step_dir)
        cmd = [
            sys.executable,
            "-u",
            str(Path(__file__).resolve()),
            "--single-arm",
            arm,
            "--system",
            str(args.system.resolve()),
            "--probe-bin",
            str(args.probe_bin.resolve()),
            "--workload",
            args.workload,
            "--mode",
            args.mode,
            "--vm",
            args.vm,
            "--artifacts-dir",
            str(step_dir),
        ]
        if vm_seed is not None:
            cmd += ["--vm-off-seed", str(vm_seed)]
        if args.keep_clones:
            cmd.append("--keep-clones")

        max_attempts = max(1, int(args.max_boot_attempts))
        for attempt in range(1, max_attempts + 1):
            print(
                f"\n=== [{idx}/{len(schedule_tokens)}] arm={tok} ({arm}) "
                f"workload={args.workload} mode={args.mode} vm={args.vm} "
                f"(attempt {attempt}/{max_attempts}) ===",
                flush=True,
            )
            proc = subprocess.run(cmd)
            if proc.returncode == 0:
                break
            boot_log_file = step_dir / "boot.log"
            boot_text = boot_log_file.read_text(errors="replace") if boot_log_file.is_file() else ""
            pre_finder_stall = (
                not (step_dir / "result.json").is_file()
                and "[READY]" not in boot_text
            )
            if attempt < max_attempts and pre_finder_stall:
                stall_dir = out_dir / f"stalled-run-{idx:02d}-{tok}-{arm}-attempt{attempt}"
                if step_dir.exists():
                    step_dir.rename(stall_dir)
                stalled_boot_attempts.append(
                    {
                        "slot_index": idx,
                        "arm": arm,
                        "attempt": attempt,
                        "retained_dir": str(stall_dir),
                        "saw_aaud_spin": "61617564" in boot_text,
                    }
                )
                print(
                    f"WARN: pre-Finder boot stall on {arm} attempt {attempt}; "
                    f"retained at {stall_dir} and retrying once",
                    flush=True,
                )
                continue
            raise RuntimeError(f"run {idx} ({tok}={arm}) failed with exit code {proc.returncode}")

        res = json.loads((step_dir / "result.json").read_text())
        if res.get("binary_build_id") != expected_build_id:
            raise RuntimeError("child binary_build_id diverged from campaign binary_build_id")
        runs_by_arm[arm].append(res)
        all_runs.append(res)

    metrics = {
        "phase_ri_instructions": lambda r: r["phase_rusage"]["ri_instructions"],
        "phase_ri_cycles": lambda r: r["phase_rusage"]["ri_cycles"],
        "phase_cpu_s": lambda r: r["phase_rusage"]["ri_cpu_s"],
        "phase_wall_s": lambda r: r["phase_rusage"]["wall_s"],
        "phase_present_frames": lambda r: r["phase_rpc_stats_delta"].get("present_frames"),
        "total_ri_instructions": lambda r: r["pre_shutdown_rusage"]["ri_instructions"],
        "ready_blocks": lambda r: r["counters"].get("ready_work", {}).get("blocks"),
        "ready_ri_instructions": lambda r: r["counters"].get("ready_insn", {}).get("instructions"),
        "ready_ilookup_hits": lambda r: r["counters"].get("ilookup", {}).get("ready", {}).get("total_hits"),
        "exit_ilookup_hits": lambda r: r["counters"].get("ilookup", {}).get("exit", {}).get("total_hits"),
        "post_ready_ilookup_hits": lambda r: r["counters"].get("ilookup_post_ready_delta", {}).get("total_hits"),
        "post_ready_delivered_dec": lambda r: r["counters"].get("post_ready_exc", {}).get("delivered_dec"),
        "post_ready_delivered_ext": lambda r: r["counters"].get("post_ready_exc", {}).get("delivered_ext"),
        "qd_fill_ticks": lambda r: r.get("quickdraw_probe", {}).get("fill_ticks"),
        "qd_copy_ticks": lambda r: r.get("quickdraw_probe", {}).get("copy_ticks"),
        "qd_total_ticks": lambda r: r.get("quickdraw_probe", {}).get("total_ticks"),
    }

    arm_stats: dict[str, dict[str, Any]] = {"standard": {}, "rage128": {}}
    comparisons: dict[str, Any] = {}
    for mname, getter in metrics.items():
        s_std = summarize_metric(_metric_values(runs_by_arm["standard"], getter))
        s_ati = summarize_metric(_metric_values(runs_by_arm["rage128"], getter))
        if s_std is not None:
            arm_stats["standard"][mname] = s_std
        if s_ati is not None:
            arm_stats["rage128"][mname] = s_ati
        if s_std and s_ati and s_std["mean"]:
            comparisons[mname] = {
                "standard_mean": s_std["mean"],
                "rage128_mean": s_ati["mean"],
                "standard_mad": s_std["mad"],
                "rage128_mad": s_ati["mad"],
                "rage_vs_standard_pct": round(
                    (s_ati["mean"] - s_std["mean"]) / s_std["mean"] * 100.0, 3
                ),
                "max_arm_cv_pct": max(s_std["cv_pct"], s_ati["cv_pct"]),
                "max_arm_mad_pct": max(s_std["mad_pct"], s_ati["mad_pct"]),
                "max_arm_range_pct": max(s_std["range_pct"], s_ati["range_pct"]),
            }

    summary = {
        "schema_version": 1,
        "profile": PROFILE,
        "workload": args.workload,
        "mode": f"{args.mode}x32",
        "vm_mode": args.vm,
        "schedule": schedule_tokens,
        "binary": str(binary),
        "binary_build_id": expected_build_id,
        "binary_sha256": expected_sha256,
        "source_system": str(args.system.resolve()),
        "vm_off_seed": str(vm_seed) if vm_seed is not None else None,
        "stalled_boot_attempts": stalled_boot_attempts,
        "arm_stats": arm_stats,
        "comparisons": comparisons,
        "runs": all_runs,
    }
    summary_path = out_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(f"\n=== Campaign Summary ({args.workload} {args.mode}x32 vm={args.vm}) ===", flush=True)
    for k in (
        "phase_ri_instructions",
        "post_ready_ilookup_hits",
        "total_ri_instructions",
        "ready_blocks",
        "qd_total_ticks",
    ):
        if k in comparisons:
            c = comparisons[k]
            print(
                f"  {k:<26}: Standard={c['standard_mean']:,.1f}  "
                f"Rage128={c['rage128_mean']:,.1f}  "
                f"delta={c['rage_vs_standard_pct']:+.2f}%  "
                f"max_cv={c['max_arm_cv_pct']:.2f}%  "
                f"max_mad={c['max_arm_mad_pct']:.2f}%  max_range={c['max_arm_range_pct']:.2f}%",
                flush=True,
            )
    print(f"Saved: {summary_path}", flush=True)
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    p.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    p.add_argument("--workload", choices=("quickdraw", "finder"), required=True)
    p.add_argument("--mode", choices=("640x480", "1024x768"), default="640x480")
    p.add_argument("--vm", choices=("on", "off-guest", "off-hybrid"), default="on")
    p.add_argument("--vm-off-seed", type=Path, default=None)
    p.add_argument("--prepare-vm-off-seed", action="store_true")
    p.add_argument("--schedule", default="C,T,C,T")
    p.add_argument("--max-boot-attempts", type=int, default=3)
    p.add_argument("--resume", action="store_true")
    p.add_argument("--single-arm", choices=("standard", "rage128"), default=None)
    p.add_argument(
        "--artifacts-dir",
        type=Path,
        default=Path(tempfile.gettempdir()) / f"display-baseline-{time.strftime('%Y%m%d-%H%M%S')}",
    )
    p.add_argument("--keep-clones", action="store_true")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if not args.system.is_file():
        print(f"INCONCLUSIVE: system disk absent: {args.system}", file=sys.stderr)
        return 4
    if args.workload == "quickdraw" and not args.probe_bin.is_file():
        print(f"INCONCLUSIVE: QuickDraw probe binary absent: {args.probe_bin}", file=sys.stderr)
        return 4
    if args.single_arm is not None:
        return run_single_arm(args)
    return run_interleaved_campaign(args)


if __name__ == "__main__":
    raise SystemExit(main())
