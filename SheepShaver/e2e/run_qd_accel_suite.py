#!/usr/bin/env python3
"""Phase 3 SheepStation Display 2D QuickDraw equivalence & matched benchmark suite.

Executes two sub-suites on universal Mac OS 9.2.2 (ROM v02.28, profile
newworld-native-product-v0228, Coherent Memory, Apple silicon macOS):

  1. `--suite equivalence`:
     - Runs `QdAccelProbe` across `standard` (oracle), `sheepstation_off`,
       `sheepstation_veto` (`NS_SHEEPSTATION_DISPLAY=0` + `ACCEL=on`),
       `sheepstation_on`, `sheepstation_fallback_hook`, and
       `sheepstation_fallback_draw` under both `VM on` and `VM off-guest`,
       requiring 100% bit-exact `rgb24` and `raw32` FNV-1a digests across the
       512x340 window, offscreen odd-stride surfaces (including 2-byte-aligned
       non-multiple-of-4 `rowBytes` 134 and 310), and 320x260 multi-page 32-bit
       GWorld, plus 26,240 untouched 16-px guard-ring pixels and 1-pixel
       RGB/pad-byte `NEG_CONTROL`.
     - Runs live multi-resolution mode-switch equivalence (`640x480x32 ->
       800x600x32 -> 1024x768x32 -> 640x480x32`) in one boot.
     - Runs live NB2 same-PID Restart verification (`Special -> Restart`) on
       `sheepstation_on`, verifying resident SheepMem disarm across restart,
       Gen-2 re-arm, and bit-exact Gen-2 `QdAccelProbe` equivalence.

  2. `--suite benchmark`:
     - Runs matched `n=2` interleaved `C,R,O,T,C,R,O,T` campaigns (`C=standard`,
       `R=rage128`, `O=sheepstation_off`, `T=sheepstation_on`) across
       `640x480x32` and `1024x768x32`, `VM on` and `VM off-guest`, for both
       `quickdraw` (`QdBaselineProbe`) and `finder` (`run_finder_workload`),
       scoring every cell against the pre-registered Gate 1 thresholds from
       `docs/dev/SHEEPSTATION-DISPLAY-W1-BASELINE.md`.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import run_display_baseline as base  # noqa: E402
from run_ati_video import wait_for_desktop  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    hilite,
    native_nvram,
    newworld as nw_mod,
    observe,
    phase_profile,
    rpc,
    session as session_mod,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, file_sha256  # noqa: E402

PROFILE = base.PROFILE
DEFAULT_SYSTEM = base.DEFAULT_SYSTEM
DEFAULT_BASELINE_PROBE_BIN = base.DEFAULT_PROBE_BIN
DEFAULT_ACCEL_PROBE_BIN = SHEEPSHAVER / "build" / "qd-accel-probe" / "QdAccelProbe.bin"
EXPECTED_CANONICAL_FIXTURE_SHA256 = (
    "3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f"
)

QD_ACCEL_READY_RE = re.compile(
    r"^\[APP\] frontApp='QdAccelProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Accel Ready' ticks=(\d+)$",
    re.M,
)
QD_ACCEL_RUNNING_RE = re.compile(
    r"^\[APP\] frontApp='QdAccelProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Accel Running' ticks=(\d+)$",
    re.M,
)
QD_ACCEL_DONE_RE = re.compile(
    r"^\[APP\] frontApp='QdAccelProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(QD Accel Done|QD Accel Fail)' ticks=(\d+)$",
    re.M,
)

SHEEPSTATION_POLICY_RE = re.compile(
    r"^\[SHEEPSTATION-DISPLAY\] policy latched: identity=SheepStation,Display "
    r"accel=(off|probe|on)\b.*$",
    re.M,
)
SHEEPSTATION_OF_RE = re.compile(
    r"^\[SHEEPSTATION-DISPLAY\] authored OF identity on video@e: "
    r"model=SheepStation,Display caps_version=1\.0 features=(0x[0-9a-fA-F]+) "
    r"control_abi=0x00010000 accel=(off|probe|on)$",
    re.M,
)
QD2D_ARMED_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] ndrv_armed table=(0x[0-9a-fA-F]+) "
    r"bridge=(0x[0-9a-fA-F]+) trigger_cmd=(\d+) trigger_kind=(\d+) "
    r"generation=(\d+) ops=\[([^\]]+)\] min_pixels=(\d+) fallback_test=(\S+)$",
    re.M,
)
QD2D_DISARMED_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] ndrv_disarmed reason=(\S+) cmd=(\d+) "
    r"generation=(\d+) disarms=(\d+)$",
    re.M,
)
QD2D_SUMMARY_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] summary accel=(\S+) fallback_test=(\S+) "
    r"generation=(\d+) arms=(\d+) disarms=(\d+)\(guest=(\d+)\) restarts=(\d+) "
    r"attempts=\{total:(\d+),fillrect:(\d+),bitblt:(\d+),other:(\d+)\} "
    r"admitted=\{total:(\d+),fillrect:(\d+),bitblt:(\d+)\} "
    r"completed=\{total:(\d+),fillrect:(\d+),bitblt:(\d+)\} "
    r"pixels=\{total:(\d+),fillrect:(\d+),bitblt:(\d+)\} "
    r"draw_fallbacks=(\d+) invalid_requests=(\d+) "
    r"fallbacks=\{inactive:(\d+),mode:(\d+),depth:(\d+),transfer:(\d+),"
    r"shape:(\d+),small:(\d+),geometry:(\d+),xlate:(\d+),forced:(\d+)\} "
    r"sync=\{host:(\d+),resident:(\d+)\} resident_inactive=(\d+)$",
    re.M,
)
QD2D_SHAPE_DECLINES_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] shape_declines "
    r"fillrect=\{count:(\d+),pixels:(\d+),ns:(\d+)\} "
    r"bitblt=\{count:(\d+),pixels:(\d+),ns:(\d+)\} "
    r"other=\{count:(\d+),pixels:(\d+),ns:(\d+)\}$",
    re.M,
)
QDDISP_NDRV_RE = re.compile(
    r"^\[SHEEPSTATION-QDDISP\] ndrv_summary armed=(\d+) registered=(\d+) "
    r"active=(\d+) exec_level=(\d+) trigger_cmd=(\d+) trigger_kind=(\d+) "
    r"hooks=(\d+) draw_calls=(\d+) sync_calls=(\d+) inactive_calls=(\d+)",
    re.M,
)
AAUD_SPIN_RE = re.compile(
    r"HOT-68K r24 page 22000400 sampled (?:[2-9]|\d{2,}) consecutive heartbeats"
    r"[\s\S]{0,400}?61617564"
)


def wait_for_desktop_fast_aaud(guest: GuestSession, timeout: float) -> bool:
    """Wait for `[READY]` while fast-aborting known pre-Finder VM-off `'aaud'` spins."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        guest.verify(require_live=True)
        txt = guest.log_text()
        if session_mod.READY_MARKER in txt:
            return True
        if AAUD_SPIN_RE.search(txt):
            raise RuntimeError(
                "pre-Finder VM-off AWACS 'aaud' spin detected (r24=22000407, a4=61617564)"
            )
        time.sleep(0.4)
    return session_mod.READY_MARKER in guest.log_text()


def _unique_stall_dir(parent: Path, prefix: str) -> Path:
    n = 1
    while (parent / f"{prefix}-attempt{n}").exists():
        n += 1
    return parent / f"{prefix}-attempt{n}"


def _terminate_bound_lease_if_unclean(
    guest: Any,
    slot_run_dir: Path | None,
    outcome: dict[str, Any] | None,
    start_floor: int,
) -> None:
    """Terminate only our own bound-lease wrapper/emulator pair on timeout or exception."""
    if outcome is not None and outcome.get("powerdown"):
        return
    lease_obj = getattr(guest, "lease_identity", None)
    run_dir_text = (
        str(slot_run_dir)
        if slot_run_dir is not None
        else getattr(lease_obj, "rundir_text", None)
        or (str(lease_obj.run_dir) if getattr(lease_obj, "run_dir", None) else None)
    )
    if not run_dir_text:
        return
    lease_file = Path(run_dir_text).parents[1] / "lease"
    if not lease_file.is_file():
        return
    lkv = nw_mod.key_value_file(lease_file)
    if lkv.get("rundir") != run_dir_text:
        return
    start_raw = lkv.get("start", "")
    if not start_raw.isdigit() or int(start_raw) < start_floor:
        return
    for key in ("emu_pid", "wrapper_pid"):
        raw_pid = lkv.get(key, "")
        if raw_pid.isdigit() and int(raw_pid) > 1:
            try:
                os.kill(int(raw_pid), signal.SIGTERM)
            except OSError:
                pass
    time.sleep(0.8)
    subprocess.run([str(TOOLS / "ss-reap.sh")], capture_output=True)

ALL_BENCH_ARMS = ("standard", "rage128", "sheepstation_off", "sheepstation_on")
SCHEDULE_TOKEN_MAP = {
    "C": "standard",
    "R": "rage128",
    "O": "sheepstation_off",
    "T": "sheepstation_on",
}


def arm_display_env(arm: str) -> dict[str, str]:
    """Return exact display environment variables for each arm."""
    if arm == "rage128":
        return {}
    env = dict(base.STANDARD_DISPLAY_ENV)
    if arm == "standard":
        env["NS_SHEEPSTATION_DISPLAY"] = "0"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "off"
    elif arm == "sheepstation_off":
        env["NS_SHEEPSTATION_DISPLAY"] = "1"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "off"
    elif arm == "sheepstation_veto":
        env["NS_SHEEPSTATION_DISPLAY"] = "0"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "on"
    elif arm == "sheepstation_on":
        env["NS_SHEEPSTATION_DISPLAY"] = "1"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "on"
    elif arm == "sheepstation_fallback_hook":
        env["NS_SHEEPSTATION_DISPLAY"] = "1"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "on"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK"] = "hook"
    elif arm == "sheepstation_fallback_draw":
        env["NS_SHEEPSTATION_DISPLAY"] = "1"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "on"
        env["NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK"] = "draw"
    else:
        raise ValueError(f"unknown display arm: {arm!r}")
    return env


def expected_caps_mode_for_arm(arm: str) -> str:
    if arm in ("standard", "sheepstation_veto"):
        return "standard"
    if arm == "sheepstation_off":
        return "sheepstation_off"
    if arm in (
        "sheepstation_on",
        "sheepstation_fallback_hook",
        "sheepstation_fallback_draw",
    ):
        return "sheepstation_on"
    return "any"


def build_accel_testout_disk(
    work: Path,
    app_bin: Path,
    *,
    app_name: str = "QdAccelProbe",
    expect_mode: str | None = None,
) -> Path:
    """Create a writable 64 MiB HFS TestOut disk containing app_bin (+ optional expect file)."""
    disk = base.build_testout_disk(work, app_bin, app_name=app_name)
    if expect_mode:
        tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
        hfs_home = work / "hfs-seed-expect"
        hfs_home.mkdir(exist_ok=True)
        expect_file = work / "qd_accel_expect.txt"
        expect_file.write_text(expect_mode + "\n", encoding="ascii")
        env = {**os.environ, "HOME": str(hfs_home)}
        mnt = subprocess.run(
            [str(tools["hmount"]), str(disk), "1"],
            env=env,
            text=True,
            capture_output=True,
        )
        if mnt.returncode != 0:
            raise RuntimeError(f"hmount TestOut partition 1 failed: {mnt.stdout}{mnt.stderr}")
        try:
            cp = subprocess.run(
                [str(tools["hcopy"]), "-t", str(expect_file), ":qd_accel_expect.txt"],
                env=env,
                text=True,
                capture_output=True,
            )
            if cp.returncode != 0:
                raise RuntimeError(f"hcopy qd_accel_expect.txt failed: {cp.stdout}{cp.stderr}")
        finally:
            subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return disk


def parse_qd2d_counters(boot_log: str) -> dict[str, Any]:
    out: dict[str, Any] = {
        "armed_events": [],
        "disarmed_events": [],
        "summary": None,
        "shape_declines": None,
        "ndrv_summary": None,
    }
    for m in QD2D_ARMED_RE.finditer(boot_log):
        out["armed_events"].append(
            {
                "table": m.group(1).lower(),
                "bridge": m.group(2).lower(),
                "trigger_cmd": int(m.group(3)),
                "trigger_kind": int(m.group(4)),
                "generation": int(m.group(5)),
                "ops": m.group(6),
                "min_pixels": int(m.group(7)),
                "fallback_test": m.group(8),
            }
        )
    for m in QD2D_DISARMED_RE.finditer(boot_log):
        out["disarmed_events"].append(
            {
                "reason": m.group(1),
                "cmd": int(m.group(2)),
                "generation": int(m.group(3)),
                "disarms": int(m.group(4)),
            }
        )
    sums = list(QD2D_SUMMARY_RE.finditer(boot_log))
    if sums:
        ms = sums[-1]
        out["summary"] = {
            "accel": ms.group(1),
            "fallback_test": ms.group(2),
            "generation": int(ms.group(3)),
            "arms": int(ms.group(4)),
            "disarms": int(ms.group(5)),
            "guest_disarms": int(ms.group(6)),
            "restarts": int(ms.group(7)),
            "attempts": {
                "total": int(ms.group(8)),
                "fillrect": int(ms.group(9)),
                "bitblt": int(ms.group(10)),
                "other": int(ms.group(11)),
            },
            "admitted": {
                "total": int(ms.group(12)),
                "fillrect": int(ms.group(13)),
                "bitblt": int(ms.group(14)),
            },
            "completed": {
                "total": int(ms.group(15)),
                "fillrect": int(ms.group(16)),
                "bitblt": int(ms.group(17)),
            },
            "pixels": {
                "total": int(ms.group(18)),
                "fillrect": int(ms.group(19)),
                "bitblt": int(ms.group(20)),
            },
            "draw_fallbacks": int(ms.group(21)),
            "invalid_requests": int(ms.group(22)),
            "fallbacks": {
                "inactive": int(ms.group(23)),
                "mode": int(ms.group(24)),
                "depth": int(ms.group(25)),
                "transfer": int(ms.group(26)),
                "shape": int(ms.group(27)),
                "small": int(ms.group(28)),
                "geometry": int(ms.group(29)),
                "xlate": int(ms.group(30)),
                "forced": int(ms.group(31)),
            },
            "sync": {
                "host": int(ms.group(32)),
                "resident": int(ms.group(33)),
            },
            "resident_inactive": int(ms.group(34)),
        }
    shapes = list(QD2D_SHAPE_DECLINES_RE.finditer(boot_log))
    if shapes:
        msh = shapes[-1]
        fr = {"count": int(msh.group(1)), "pixels": int(msh.group(2)), "ns": int(msh.group(3))}
        bl = {"count": int(msh.group(4)), "pixels": int(msh.group(5)), "ns": int(msh.group(6))}
        ot = {"count": int(msh.group(7)), "pixels": int(msh.group(8)), "ns": int(msh.group(9))}
        out["shape_declines"] = {
            "fillrect": fr,
            "bitblt": bl,
            "other": ot,
            "total_count": fr["count"] + bl["count"] + ot["count"],
            "total_pixels": fr["pixels"] + bl["pixels"] + ot["pixels"],
            "total_ns": fr["ns"] + bl["ns"] + ot["ns"],
        }
    ndrv_sums = list(QDDISP_NDRV_RE.finditer(boot_log))
    if ndrv_sums:
        mn = ndrv_sums[-1]
        out["ndrv_summary"] = {
            "armed": int(mn.group(1)),
            "registered": int(mn.group(2)),
            "active": int(mn.group(3)),
            "exec_level": int(mn.group(4)),
            "trigger_cmd": int(mn.group(5)),
            "trigger_kind": int(mn.group(6)),
            "hooks": int(mn.group(7)),
            "draw_calls": int(mn.group(8)),
            "sync_calls": int(mn.group(9)),
            "inactive_calls": int(mn.group(10)),
        }
    return out


def verify_arm_adapter_witness(
    arm: str, boot_log: str, counters: dict[str, Any], qd2d: dict[str, Any], workload: str
) -> dict[str, Any]:
    """Fail-closed verification of display adapter & 2D acceleration receipts."""
    if arm == "rage128":
        m_ati = base.RAGE_IDENTITY_RE.search(boot_log)
        pm4 = counters.get("ati_pm4")
        a2d = counters.get("ati_2d")
        if not m_ati or not pm4 or not a2d:
            raise RuntimeError("Rage 128 Pro identity/PM4/2D witnesses missing")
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
        if qd2d["summary"] is not None:
            raise RuntimeError(f"Rage 128 unexpectedly emitted [SHEEPSTATION-QD2D]: {qd2d}")
        return {
            "kind": "ati-rage128ps-ndrv",
            "line": m_ati.group(0),
            "pm4_launches": pm4["launches"],
            "accepted_2d_ops": acc_2d,
        }

    m_std = base.STANDARD_SCANOUT_RE.search(boot_log)
    if not m_std:
        raise RuntimeError(f"{arm}: [M11-FB] scanout witness missing")
    if base.RAGE_IDENTITY_RE.search(boot_log) or "ati_pm4" in counters:
        raise RuntimeError(f"{arm}: unexpectedly activated ATI Rage 128")

    if arm in ("standard", "sheepstation_veto"):
        if SHEEPSTATION_POLICY_RE.search(boot_log) or SHEEPSTATION_OF_RE.search(boot_log):
            raise RuntimeError(f"{arm}: Standard Display unexpectedly enabled SheepStation identity")
        if qd2d["summary"] is not None or qd2d["armed_events"]:
            raise RuntimeError(f"{arm}: Standard Display unexpectedly armed SheepStation 2D accel: {qd2d}")
        if (
            arm == "sheepstation_veto"
            and "NS_SHEEPSTATION_DISPLAY_ACCEL ignored because NS_SHEEPSTATION_DISPLAY is explicitly off"
            not in boot_log
        ):
            raise RuntimeError("sheepstation_veto missing [MACHINE] veto warning in boot.log")
        return {"kind": "standard-unaccelerated", "line": m_std.group(0)}

    m_pol = SHEEPSTATION_POLICY_RE.search(boot_log)
    m_of = SHEEPSTATION_OF_RE.search(boot_log)
    if not m_pol or not m_of:
        raise RuntimeError(f"{arm}: missing [SHEEPSTATION-DISPLAY] policy/OF witness")

    s2d = qd2d["summary"]
    if arm == "sheepstation_off":
        if m_pol.group(1) != "off" or m_of.group(1).lower() != "0x00000003":
            raise RuntimeError(f"sheepstation_off wrong OF features/mode: {m_of.group(0)}")
        if qd2d["armed_events"]:
            raise RuntimeError(f"sheepstation_off unexpectedly armed 2D hooks: {qd2d}")
        if s2d is not None and (s2d["attempts"]["total"] != 0 or s2d["admitted"]["total"] != 0):
            raise RuntimeError(f"sheepstation_off recorded non-zero 2D attempts: {s2d}")
        return {"kind": "sheepstation-off", "of_line": m_of.group(0)}

    if m_pol.group(1) != "on" or m_of.group(1).lower() != "0x0000001b":
        raise RuntimeError(f"{arm}: expected accel=on features=0x0000001b, got {m_of.group(0)}")
    if s2d is None or not qd2d["armed_events"]:
        raise RuntimeError(f"{arm}: missing [SHEEPSTATION-QD2D] armed/summary receipt")
    if s2d["invalid_requests"] != 0:
        raise RuntimeError(f"{arm}: invalid_requests={s2d['invalid_requests']} != 0: {s2d}")
    sd_split = qd2d.get("shape_declines")
    if sd_split is not None and sd_split["total_count"] != s2d["fallbacks"]["shape"]:
        raise RuntimeError(
            f"{arm}: shape_declines total_count={sd_split['total_count']} != "
            f"fallbacks.shape={s2d['fallbacks']['shape']}: {qd2d}"
        )

    if arm == "sheepstation_fallback_hook":
        if (
            s2d["attempts"]["total"] <= 0
            or s2d["admitted"]["total"] != 0
            or s2d["completed"]["total"] != 0
            or s2d["fallbacks"]["forced"] <= 0
        ):
            raise RuntimeError(f"hook forced-fallback counters unexpected: {s2d}")
        return {"kind": "sheepstation-fallback-hook", "qd2d": s2d}

    if arm == "sheepstation_fallback_draw":
        if (
            s2d["admitted"]["fillrect"] <= 0
            or s2d["admitted"]["bitblt"] <= 0
            or s2d["draw_fallbacks"] != s2d["admitted"]["total"]
            or s2d["completed"]["total"] != 0
            or s2d["fallbacks"]["forced"] != s2d["admitted"]["total"]
        ):
            raise RuntimeError(f"draw forced-fallback counters unexpected: {s2d}")
        return {"kind": "sheepstation-fallback-draw", "qd2d": s2d}

    # Normal sheepstation_on: require zero draw_fallbacks and real completed 2D work.
    if s2d["draw_fallbacks"] != 0 or s2d["completed"]["total"] != s2d["admitted"]["total"]:
        raise RuntimeError(f"sheepstation_on dropped or fell back after admit: {s2d}")
    if s2d["completed"]["fillrect"] <= 0 or s2d["completed"]["bitblt"] <= 0:
        raise RuntimeError(f"sheepstation_on did not complete both fillrect and bitblt: {s2d}")
    if workload == "quickdraw":
        # QdBaselineProbe executes 4,096 timed fills + 2,048 setup fills + canvas setups (>= 6,144)
        # and 1,024 overlapping CopyBits (>= 1,024).
        if s2d["completed"]["fillrect"] < 6144 or s2d["completed"]["bitblt"] < 1024:
            raise RuntimeError(
                f"sheepstation_on QdBaselineProbe completed fewer ops than workload minimum: {s2d}"
            )
    elif workload == "equivalence":
        fb = s2d["fallbacks"]
        for req_reason in ("depth", "transfer", "shape", "small"):
            if fb.get(req_reason, 0) <= 0:
                raise RuntimeError(
                    f"sheepstation_on equivalence probe did not exercise fallback reason {req_reason!r}: {s2d}"
                )
        if sd_split is None:
            raise RuntimeError(f"sheepstation_on missing [SHEEPSTATION-QD2D] shape_declines line: {qd2d}")
        if sd_split["fillrect"]["count"] <= 0 or sd_split["fillrect"]["pixels"] <= 0:
            raise RuntimeError(f"sheepstation_on equivalence missing fillrect shape declines: {sd_split}")
        if sd_split["bitblt"]["count"] <= 0:
            raise RuntimeError(f"sheepstation_on equivalence missing bitblt shape declines: {sd_split}")
    return {"kind": "sheepstation-2d-on", "of_line": m_of.group(0), "qd2d": s2d, "shape_declines": sd_split}


DEPTH16_STEPS = ("fills", "overlap", "offscreen", "colorized", "other_modes", "gworld")


def parse_qd_accel_journal(journal: str, *, expected_w: int, expected_h: int) -> dict[str, Any]:
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    for ln in lines:
        if ln.startswith("FAIL ") or "interrupted" in ln:
            raise RuntimeError(f"QdAccelProbe journal reported failure: {ln}")

    mode_m = re.search(
        r"^INFO MODE depth=(\d+) mode=(\d+)x(\d+) rowBytes=(\d+) baseAddr=(0x[0-9a-fA-F]+) gdRefNum=(-?\d+)$",
        journal,
        re.M,
    )
    if not mode_m:
        raise RuntimeError(f"QdAccelProbe missing INFO MODE:\n{journal}")
    depth = int(mode_m.group(1))
    mw = int(mode_m.group(2))
    mh = int(mode_m.group(3))
    row_bytes = int(mode_m.group(4))
    base_addr = mode_m.group(5).lower()
    if depth != 32 or mw != expected_w or mh != expected_h or int(base_addr, 16) != 0x81000000:
        raise RuntimeError(
            f"QdAccelProbe unexpected mode/base: {mw}x{mh}x{depth} base={base_addr} "
            f"(wanted {expected_w}x{expected_h}x32 @ 0x81000000)"
        )

    for req in (
        "PASS DRIVER_STATUS ",
        "PASS DISPLAY_CAPS ",
        "PASS PIXMAP_AUTH ",
        "PASS NEG_CONTROL ",
        "PASS GUARD_RING_16PX guard_pixels=26240 bad=0 ",
        "PASS HANDSHAKE start=g done=title quit=q",
        "SUMMARY probe=pass ",
    ):
        if req not in journal:
            raise RuntimeError(f"QdAccelProbe missing {req!r}:\n{journal}")

    stages: dict[str, dict[str, str]] = {}
    for idx, tag in enumerate(
        (
            "SUITE_1_SOLID_FILLS",
            "SUITE_2_CLIPPED_EDGES",
            "SUITE_3_ODD_STRIDES",
            "SUITE_4_OVERLAP_BIDIR",
            "SUITE_5_MASKS_PATTERNS",
            "SUITE_6_TRANSFER_MODES_SCALE",
            "SUITE_7_OFFSCREEN_GWORLDS",
            "SUITE_8_BOUNDARY_GEOMETRY",
            "SUITE_9_THRESHOLD_63_64_65",
            "SUITE_10_COLORED_XOR_FALLBACK",
        ),
        1,
    ):
        sm = re.search(
            rf"^PASS {tag} rgb24=(0x[0-9a-fA-F]+) raw32=(0x[0-9a-fA-F]+) guard_bad=0$",
            journal,
            re.M,
        )
        if not sm:
            raise RuntimeError(f"QdAccelProbe missing stage {idx} ({tag}) PASS digest:\n{journal}")
        stages[tag] = {"rgb24": sm.group(1).lower(), "raw32": sm.group(2).lower()}

    thresh_m = re.search(
        r"^THRESHOLD_63_64_65_DIGEST px63_rgb24=(0x[0-9a-fA-F]+) px63_raw32=(0x[0-9a-fA-F]+) "
        r"px64_rgb24=(0x[0-9a-fA-F]+) px64_raw32=(0x[0-9a-fA-F]+) "
        r"px65_rgb24=(0x[0-9a-fA-F]+) px65_raw32=(0x[0-9a-fA-F]+)$",
        journal,
        re.M,
    )
    if not thresh_m:
        raise RuntimeError(f"QdAccelProbe missing THRESHOLD_63_64_65_DIGEST line:\n{journal}")

    xor_receipts: dict[str, dict[str, Any]] = {}
    for xtag in ("XOR32_SRCXOR", "XOR32_NOTSRCXOR"):
        xm = re.search(
            rf"^PASS {xtag} first_rgb24=(0x[0-9a-fA-F]+) first_raw32=(0x[0-9a-fA-F]+) "
            r"restored=1 clipped_ok=1 border_ok=1$",
            journal,
            re.M,
        )
        if not xm:
            raise RuntimeError(f"QdAccelProbe missing {xtag} PASS receipt:\n{journal}")
        xor_receipts[xtag] = {
            "first_rgb24": xm.group(1).lower(),
            "first_raw32": xm.group(2).lower(),
            "restored": True,
            "clipped_ok": True,
            "border_ok": True,
        }
    for xtag in ("XOR16_SRCXOR", "XOR16_NOTSRCXOR"):
        xm = re.search(
            rf"^PASS {xtag} first_fnv16=(0x[0-9a-fA-F]+) restored=1 clipped_ok=1 border_ok=1$",
            journal,
            re.M,
        )
        if not xm:
            raise RuntimeError(f"QdAccelProbe missing {xtag} PASS receipt:\n{journal}")
        xor_receipts[xtag] = {
            "first_fnv16": xm.group(1).lower(),
            "restored": True,
            "clipped_ok": True,
            "border_ok": True,
        }

    odd_m = re.search(
        r"^ODD_STRIDE_DIGEST rgb24=(0x[0-9a-fA-F]+) raw32=(0x[0-9a-fA-F]+)$",
        journal,
        re.M,
    )
    off_m = re.search(
        r"^OFFSCREEN_BIG32_DIGEST rgb24=(0x[0-9a-fA-F]+) raw32=(0x[0-9a-fA-F]+) "
        r"baseAddr=(0x[0-9a-fA-F]+) bytes=(\d+)$",
        journal,
        re.M,
    )
    pix_m = re.search(
        r"^PIXEL_DIGEST rgb24=(0x[0-9a-fA-F]+) raw32=(0x[0-9a-fA-F]+) samples=([0-9a-fA-F,]+)$",
        journal,
        re.M,
    )
    if not odd_m or not off_m or not pix_m:
        raise RuntimeError(f"QdAccelProbe missing digest summary lines:\n{journal}")

    # Suite 11 draws with the screen in Thousands. The probe cannot know the right pixels, so
    # its PASS says nothing about them: the digests must be compared with the oracle arm.
    depth16_steps = {
        name: digest.lower()
        for name, digest in re.findall(
            r"^DEPTH16_STEP (\w+) raw16=(0x[0-9a-fA-F]+)$", journal, re.M
        )
    }
    d16_m = re.search(
        r"^PASS DEPTH16_DIGEST all=(0x[0-9a-fA-F]+) guard_bad=0 neg_control=1$", journal, re.M
    )
    if set(depth16_steps) != set(DEPTH16_STEPS) or not d16_m:
        raise RuntimeError(f"QdAccelProbe missing 16-bit screen digests:\n{journal}")

    return {
        "depth": depth,
        "depth16_digest": {"all": d16_m.group(1).lower(), "steps": depth16_steps},
        "mode": f"{mw}x{mh}",
        "row_bytes": row_bytes,
        "base_addr": base_addr,
        "stages": stages,
        "threshold_63_64_65_digest": {
            "px63": {"rgb24": thresh_m.group(1).lower(), "raw32": thresh_m.group(2).lower()},
            "px64": {"rgb24": thresh_m.group(3).lower(), "raw32": thresh_m.group(4).lower()},
            "px65": {"rgb24": thresh_m.group(5).lower(), "raw32": thresh_m.group(6).lower()},
        },
        "colored_xor_fallback": xor_receipts,
        "odd_stride_digest": {
            "rgb24": odd_m.group(1).lower(),
            "raw32": odd_m.group(2).lower(),
        },
        "offscreen_big32_digest": {
            "rgb24": off_m.group(1).lower(),
            "raw32": off_m.group(2).lower(),
            "base_addr": off_m.group(3).lower(),
            "bytes": int(off_m.group(4)),
        },
        "pixel_digest": {
            "rgb24": pix_m.group(1).lower(),
            "raw32": pix_m.group(2).lower(),
            "samples": pix_m.group(3).lower().split(","),
        },
    }


def _drive_qd_accel_probe_once(
    guest: GuestSession,
    driver: UiDriver,
    console: Any,
    screenshot_path: Path,
    expected_w: int,
    expected_h: int,
) -> dict[str, Any]:
    """Launch TestOut:QdAccelProbe, perform g/q foreground handshake, and return focus metrics."""
    finder.open_path(
        driver,
        ("TestOut",),
        focus_desktop=True,
        timeout=35.0,
        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
    )
    launch_offset = len(guest.log_text())
    finder.open_app(
        driver,
        "QdAccelProbe",
        parent_title="TestOut",
        window_title="QD Accel Ready",
        timeout=35.0,
    )

    ready_deadline = time.monotonic() + 15.0
    ready_match = None
    while time.monotonic() < ready_deadline:
        ready_match = QD_ACCEL_READY_RE.search(guest.log_text()[launch_offset:])
        if ready_match is not None:
            break
        time.sleep(0.05)
    if ready_match is None:
        raise RuntimeError("QdAccelProbe did not emit [APP] 'QD Accel Ready' within 15s")
    ready_ticks = int(ready_match.group(1))
    time.sleep(0.15)

    phase_offset = len(guest.log_text())
    done_deadline = time.monotonic() + 40.0
    last_send = 0.0
    done_match = None
    while time.monotonic() < done_deadline:
        slice_text = guest.log_text()[phase_offset:]
        done_match = QD_ACCEL_DONE_RE.search(slice_text)
        if done_match is not None:
            break
        now = time.monotonic()
        if (now - last_send) >= 2.0 and QD_ACCEL_RUNNING_RE.search(slice_text) is None:
            driver.type_text("g", delay=0.02)
            last_send = now
        time.sleep(0.02)
    if done_match is None:
        raise RuntimeError("QdAccelProbe did not emit foreground 'QD Accel Done' within 40s")
    if done_match.group(1) != "QD Accel Done":
        raise RuntimeError(f"QdAccelProbe reported failure window title: {done_match.group(1)!r}")
    done_ticks = int(done_match.group(2))

    console.capture(str(screenshot_path))
    _, cap_size = base._image_sha256(screenshot_path)
    if cap_size != (expected_w, expected_h):
        raise RuntimeError(f"console size {cap_size} != ({expected_w}, {expected_h})")

    quit_offset = len(guest.log_text())
    quit_deadline = time.monotonic() + 15.0
    last_quit_send = 0.0
    finder_match = None
    while time.monotonic() < quit_deadline:
        finder_match = base.FINDER_RETURN_RE.search(guest.log_text()[quit_offset:])
        if finder_match is not None:
            break
        now = time.monotonic()
        if (now - last_quit_send) >= 2.0:
            driver.type_text("q", delay=0.02)
            last_quit_send = now
        time.sleep(0.05)
    if finder_match is None:
        raise RuntimeError("QdAccelProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {
        "ready_ticks": ready_ticks,
        "done_ticks": done_ticks,
        "finder_return_ticks": int(finder_match.group(1)),
        "guest_phase_ticks": done_ticks - ready_ticks,
    }


def run_single_equivalence_case(
    *,
    case_kind: str,
    arm: str,
    vm_mode: str,
    mode: str,
    system_disk: Path,
    vm_off_seed: Path | None,
    accel_probe_bin: Path,
    run_dir: Path,
    keep_clones: bool = False,
) -> dict[str, Any]:
    """Execute one equivalence, mode-switch, or NB2 same-PID Restart run."""
    target_w, target_h = (int(x) for x in mode.split("x"))
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())

    if vm_mode == "off-guest":
        if vm_off_seed is None or not vm_off_seed.is_file():
            raise RuntimeError("vm_mode=off-guest requires vm_off_seed")
        boot_source = vm_off_seed.resolve()
        vm_env_val = "0"
        expect_policy = vm_policy.GUEST_CONTROLLED
        disk_asks_vm = False
    else:
        boot_source = system_disk.resolve()
        vm_env_val = "0"
        expect_policy = vm_policy.GUEST_CONTROLLED
        disk_asks_vm = True

    exchange_disk = build_accel_testout_disk(
        run_dir,
        accel_probe_bin.resolve(),
        app_name="QdAccelProbe",
        expect_mode=expected_caps_mode_for_arm(arm),
    )

    extra_env: dict[str, str] = {
        **arm_display_env(arm),
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_READY_CPU": "1",
        "NS_TERM_DUMP": "1",
        "NS_JIT_PHASE_LEDGER": "1",
        "NS_RTC_EPOCH": os.environ.get("NS_RTC_EPOCH", "3879871200"),
        "NS_M18_GUEST_VM_OFF": vm_env_val,
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if vm_mode == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange_disk),
    }

    record: dict[str, Any] = {
        "schema_version": 1,
        "profile": PROFILE,
        "case_kind": case_kind,
        "arm": arm,
        "vm_mode": vm_mode,
        "requested_mode": f"{target_w}x{target_h}x32",
        "boot_source": str(boot_source),
        "verdict": "UNMEASURED",
    }

    try:
        shutdown: dict[str, Any] | None = None
        slot_run_dir: Path | None = None
        with GuestSession(
            boot_source,
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=extra_env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            # Preserve the same launch path on the reference and accelerated arms.
            finder_shadow=False,
            admission_mode="shared",
            allow_exclusive_admission=True,
            timeout=360,
            emulator_args=("--ether", "slirp", "--screen", f"win/{target_w}/{target_h}"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                emu_pid, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = base.build_identity_for(binary_path)
                record["exact_lease_identity"] = {
                    "emu_pid": emu_pid,
                    "token": lease_token,
                    "lease": guest.lease_identity.to_dict(),
                }

                ready_timeout = 160.0 if vm_mode == "on" else 80.0
                if not wait_for_desktop_fast_aaud(guest, ready_timeout):
                    raise RuntimeError(f"Finder desktop not reached within {ready_timeout:.0f}s")
                time.sleep(3.0)

                endpoint = rpc.socket_path_from_log(guest.log_text())
                if endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")

                record["mode_setup"] = base.ensure_guest_mode(endpoint, target_w, target_h)

                mount_deadline = time.monotonic() + 45.0
                while time.monotonic() < mount_deadline:
                    if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                        break
                    time.sleep(0.3)
                else:
                    raise RuntimeError("TestOut exchange disk did not mount within 45s")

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

                if case_kind == "equivalence":
                    record["probe_focus"] = _drive_qd_accel_probe_once(
                        guest,
                        driver,
                        console,
                        run_dir / "qd-accel-post.png",
                        target_w,
                        target_h,
                    )
                    final_w, final_h = target_w, target_h

                elif case_kind == "mode_switch":
                    # Booted with --screen win/1024/768 (which advertises 1024x768,
                    # 800x600, and 640x480):
                    #   1. Run full QdAccelProbe at 1024x768x32 (stride=4096)
                    #   2. Switch live 1024x768x32 -> 800x600x32 (stride=3200) and capture console
                    #   3. Switch live 800x600x32 -> 640x480x32 (stride=2560), exercise Finder
                    #      window open/close redraws at 640x480x32, and capture console
                    #   4. Switch live 640x480x32 -> 1024x768x32 (stride=4096; Control Strip
                    #      returns below y=456 > 392) and run full QdAccelProbe #2 bit-exact
                    focus_1024_initial = _drive_qd_accel_probe_once(
                        guest,
                        driver,
                        console,
                        run_dir / "qd-accel-1024x768-initial.png",
                        1024,
                        768,
                    )

                    sw_800 = base.ensure_guest_mode(endpoint, 800, 600)
                    console = guest.reconnect_console()
                    console.capture(str(run_dir / "mode-switch-800x600.png"))
                    _, sz_800 = base._image_sha256(run_dir / "mode-switch-800x600.png")
                    if sz_800 != (800, 600):
                        raise RuntimeError(f"expected 800x600 console frame, got {sz_800}")

                    sw_640 = base.ensure_guest_mode(endpoint, 640, 480)
                    console = guest.reconnect_console()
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
                    finder.open_path(
                        driver,
                        ("TestOut",),
                        focus_desktop=True,
                        timeout=30.0,
                        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    )
                    console.capture(str(run_dir / "mode-switch-640x480-finder.png"))
                    _, sz_640 = base._image_sha256(run_dir / "mode-switch-640x480-finder.png")
                    if sz_640 != (640, 480):
                        raise RuntimeError(f"expected 640x480 console frame, got {sz_640}")
                    finder.close_to_desktop(driver, timeout=25.0)

                    sw_1024 = base.ensure_guest_mode(endpoint, 1024, 768)
                    console = guest.reconnect_console()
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
                    focus_1024_back = _drive_qd_accel_probe_once(
                        guest,
                        driver,
                        console,
                        run_dir / "qd-accel-1024x768-back.png",
                        1024,
                        768,
                    )
                    record["mode_switches"] = {
                        "to_800x600": sw_800,
                        "to_640x480": sw_640,
                        "back_to_1024x768": sw_1024,
                    }
                    record["probe_focus"] = {
                        "at_1024x768_initial": focus_1024_initial,
                        "at_1024x768_back": focus_1024_back,
                    }
                    final_w, final_h = 1024, 768

                elif case_kind == "restart_nb2":
                    focus_gen1 = _drive_qd_accel_probe_once(
                        guest,
                        driver,
                        console,
                        run_dir / "qd-accel-gen1.png",
                        target_w,
                        target_h,
                    )
                    snap_finder = driver.wait_for(
                        finder.is_finder_owner, step="finder-before-restart", timeout=25.0
                    )
                    gen2_log_mark = len(guest.log_text())
                    hilite.finder_shutdown_select(
                        console,
                        item_y=hilite.special_item_y(snap_finder, ("Restart",)),
                        confirm=lambda: session_mod.RESET_ACK_MARKER in guest.current_log_slice(),
                        timeout=30,
                    )
                    restart_epoch = guest.await_same_pid_restart(
                        ready_timeout=180.0 if vm_mode == "on" else 95.0
                    )
                    time.sleep(3.0)
                    emu_pid_after, token_after = base.exact_lease_identity(
                        slot_run_dir, min_start=invocation_start, require_live=True
                    )
                    if emu_pid_after != emu_pid or token_after != lease_token:
                        raise RuntimeError(
                            f"same-PID Restart altered lease identity: ({emu_pid},{lease_token}) -> ({emu_pid_after},{token_after})"
                        )
                    # The console refuses input from a client bound to the boot before the Restart.
                    console = guest.reconnect_console()
                    driver = UiDriver(
                        session=guest,
                        console=console,
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=run_dir,
                    )
                    # Wait for TestOut exchange disk remount in Gen 2.
                    remount_deadline = time.monotonic() + 45.0
                    while time.monotonic() < remount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text()[gen2_log_mark:]:
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("TestOut exchange disk did not remount after same-PID Restart")

                    endpoint_gen2 = rpc.socket_path_from_log(guest.log_text())
                    if endpoint_gen2 is None:
                        raise RuntimeError("RPC endpoint missing after Restart")
                    mode_gen2 = base.ensure_guest_mode(endpoint_gen2, target_w, target_h)
                    focus_gen2 = _drive_qd_accel_probe_once(
                        guest,
                        driver,
                        console,
                        run_dir / "qd-accel-gen2.png",
                        target_w,
                        target_h,
                    )
                    record["restart_nb2"] = {
                        "epoch": restart_epoch.epoch,
                        "same_emu_pid": emu_pid_after == emu_pid,
                        "emu_pid": emu_pid_after,
                        "mode_gen2": mode_gen2,
                        "focus_gen1": focus_gen1,
                        "focus_gen2": focus_gen2,
                    }
                    final_w, final_h = target_w, target_h
                else:
                    raise ValueError(f"unknown case_kind: {case_kind!r}")

                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
                record["shutdown"] = shutdown
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, run_dir)
                _terminate_bound_lease_if_unclean(guest, slot_run_dir, shutdown, invocation_start)
    finally:
        if not keep_clones:
            clone_disk.unlink(missing_ok=True)

    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch_fields = nw_mod.key_value_file(run_dir / "launch")
    record["launch_binary_build_id"] = launch_fields.get("binary_build_id")
    record["boot_sig"] = launch_fields.get("boot_sig")
    if record["launch_binary_build_id"] != record["binary_build_id"]:
        raise RuntimeError("launch binary_build_id mismatch")

    if not base.ARCH_FINAL_RE.findall(boot_log) or not base.SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing v02.28 Coherent Memory or osVersion=0x0922 witness")

    vm_ev = vm_policy.read(boot_log)
    vm_fails = vm_policy.policy_failures(
        boot_log, expect=expect_policy, disk_asks_for_vm=disk_asks_vm
    )
    record["vm_policy"] = vm_ev.to_dict()
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")

    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = {
        **dserr.to_dict(),
        "samples_count": len(dserr.samples),
        "transitions": base.dserr_transitions(dserr.samples),
    }
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest DSErrCode/crash detected: {record['dserr']}")

    fp = fast_path.receipts(boot_log, runner="qd-accel-suite")
    ss_fp_out = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
    ).strip()
    record["fastpath"] = {**fp, "ss_fastpath_cli": ss_fp_out}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")

    counters = base.parse_boot_counters(boot_log)
    qd2d = parse_qd2d_counters(boot_log)
    record["counters"] = counters
    record["qd2d"] = qd2d
    record["adapter_witness"] = verify_arm_adapter_witness(
        arm, boot_log, counters, qd2d, "equivalence"
    )

    if case_kind == "restart_nb2":
        s2d = qd2d["summary"]
        assert s2d is not None
        generations_armed = [ev["generation"] for ev in qd2d["armed_events"]]
        disarm_reasons = [ev["reason"] for ev in qd2d["disarmed_events"]]
        if (
            s2d["restarts"] < 1
            or s2d["arms"] < 2
            or s2d["disarms"] < 1
            or len(set(generations_armed)) < 2
            or "same_pid_restart" not in disarm_reasons
        ):
            raise RuntimeError(
                f"NB2 same-PID Restart missing disarm/re-arm receipts across generations: {qd2d}"
            )

    journal = base.read_testout_journal(
        exchange_disk, run_dir, journal_name="qd_accel_probe.txt"
    )
    (run_dir / "qd_accel_probe.txt").write_text(journal)
    record["accel_probe"] = parse_qd_accel_journal(
        journal, expected_w=final_w, expected_h=final_h
    )
    if not keep_clones:
        exchange_disk.unlink(missing_ok=True)

    sd = record["shutdown"]
    clean_sd = (
        sd.get("exit_code") == 0
        and bool(sd.get("powerdown"))
        and observe.saw_clean_shutdown(boot_log)
    )
    record["clean_shutdown"] = clean_sd
    if not clean_sd:
        raise RuntimeError(f"unclean shutdown: {sd}")

    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    pix = record["accel_probe"]["pixel_digest"]
    print(
        f"PASS [{case_kind} arm={arm} mode={mode} vm={vm_mode}]: "
        f"rgb24={pix['rgb24']} raw32={pix['raw32']} "
        f"fastpath={fp.get('jitFastPathState')} dserr={dserr.status}",
        flush=True,
    )
    return record


def _assert_digests_equal(oracle: dict[str, Any], candidate: dict[str, Any], label: str) -> None:
    o_p = oracle["accel_probe"]
    c_p = candidate["accel_probe"]
    for key in ("pixel_digest", "odd_stride_digest", "offscreen_big32_digest"):
        for sub in ("rgb24", "raw32"):
            if o_p[key][sub] != c_p[key][sub]:
                raise RuntimeError(
                    f"PIXEL PARITY FAILURE on {label} {key}.{sub}: "
                    f"got {c_p[key][sub]} != standard oracle {o_p[key][sub]}"
                )
    if o_p["pixel_digest"]["samples"] != c_p["pixel_digest"]["samples"]:
        raise RuntimeError(
            f"SAMPLE PARITY FAILURE on {label}: {c_p['pixel_digest']['samples']} != {o_p['pixel_digest']['samples']}"
        )
    for st_name, o_st in o_p["stages"].items():
        c_st = c_p["stages"].get(st_name)
        if c_st != o_st:
            raise RuntimeError(
                f"STAGE PARITY FAILURE on {label} {st_name}: got {c_st} != standard oracle {o_st}"
            )
    if o_p["depth16_digest"] != c_p["depth16_digest"]:
        raise RuntimeError(
            f"16-BIT DIGEST PARITY FAILURE on {label}: "
            f"got {c_p['depth16_digest']} != oracle {o_p['depth16_digest']}"
        )
    if o_p.get("threshold_63_64_65_digest") != c_p.get("threshold_63_64_65_digest"):
        raise RuntimeError(
            f"THRESHOLD 63/64/65 PARITY FAILURE on {label}: "
            f"got {c_p.get('threshold_63_64_65_digest')} != oracle {o_p.get('threshold_63_64_65_digest')}"
        )
    if o_p.get("colored_xor_fallback") != c_p.get("colored_xor_fallback"):
        raise RuntimeError(
            f"COLORED XOR PARITY FAILURE on {label}: "
            f"got {c_p.get('colored_xor_fallback')} != oracle {o_p.get('colored_xor_fallback')}"
        )


def prepare_symmetric_vm_off_seed(
    source: Path, seed_dest: Path, work_dir: Path
) -> dict[str, Any]:
    """Create a private VM-off seed clone via Memory control panel (`STANDARD_DISPLAY_ENV`).

    WHY (`STANDARD_DISPLAY_ENV`, matching `run_display_baseline.py:870`):
    preparing the VM-off seed with `NS_M18_DEV_ATI=0` clears ATI preferences on
    shutdown; preparing a VM-off seed with `NS_M18_DEV_ATI=1` leaves active ATI
    preferences on disk that cause subsequent `NS_M18_DEV_ATI=0` VM-off boots
    to hit the pre-Finder `'aaud'` (`61617564`) spin (`50/50` under quiet host
    load). `allow_exclusive_admission=True` permits preparation under either
    shared or exclusive host admission.
    """
    from run_newworld_virtual_memory import memory_vm_controls

    work_dir.mkdir(parents=True, exist_ok=True)
    seed_dest.parent.mkdir(parents=True, exist_ok=True)
    if os.path.exists(seed_dest) and os.path.samefile(source, seed_dest):
        raise ValueError("VM-off seed destination must not alias source disk")
    extra_env = {
        **base.STANDARD_DISPLAY_ENV,
        "NS_OPENGL_SPIKE": "0",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_UI_AUTH": "1",
        "NS_TERM_DUMP": "1",
    }
    seed_start = int(time.time()) - 2
    seed_shutdown: dict[str, Any] | None = None
    seed_slot_run_dir: Path | None = None
    with GuestSession(
        source,
        work_dir / "ui",
        profile=PROFILE,
        clone_dest=seed_dest,
        extra_env=extra_env,
        native=native_nvram.launch_inputs("off"),
        foreground_qualified=True,
        # This private seed feeds both sides of the comparison.
        finder_shadow=False,
        admission_mode="shared",
        allow_exclusive_admission=True,
        timeout=240,
        emulator_args=("--ether", "slirp", "--screen", "win/640/480"),
    ) as guest:
        try:
            seed_slot_run_dir = guest.lease_identity.run_dir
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
            seed_shutdown = guest.shutdown(timeout=90.0)
            if seed_shutdown["exit_code"] != 0 or not seed_shutdown["powerdown"]:
                raise RuntimeError(f"VM-off seed shutdown failed: {seed_shutdown}")
        finally:
            guest.runner.copy_artifacts(work_dir)
            _terminate_bound_lease_if_unclean(guest, seed_slot_run_dir, seed_shutdown, seed_start)
    seed_sha = file_sha256(seed_dest)
    receipt = {
        "adapter": "standard",
        "source": str(source),
        "seed": str(seed_dest),
        "seed_sha256": seed_sha,
        "memory_before": before,
        "memory_after": after,
        "shutdown": seed_shutdown,
    }
    (work_dir / "vm-off-seed-receipt.json").write_text(
        json.dumps(receipt, indent=2, sort_keys=True) + "\n"
    )
    return receipt


def _ensure_vm_off_seed_subprocess(system_disk: Path, vm_seed: Path) -> None:
    if vm_seed.is_file():
        return
    print(f"=== Preparing private VM-off seed at {vm_seed} ===", flush=True)
    cmd = [
        sys.executable,
        "-u",
        str(Path(__file__).resolve()),
        "--prepare-vm-off-seed-only",
        "--system",
        str(system_disk.resolve()),
        "--vm-off-seed",
        str(vm_seed.resolve()),
    ]
    proc = subprocess.run(cmd)
    if proc.returncode != 0 or not vm_seed.is_file():
        raise RuntimeError(f"VM-off seed preparation failed (rc={proc.returncode})")


def run_equivalence_suite(args: argparse.Namespace) -> int:
    out_dir = args.artifacts_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    binary = (SHEEPSHAVER / "src" / "Unix" / "SheepShaver").resolve()
    expected_build_id = base.build_identity_for(binary)
    expected_sha256 = file_sha256(binary)

    sys_sha_before = file_sha256(args.system.resolve())
    if (
        args.system.resolve() == DEFAULT_SYSTEM.resolve()
        and sys_sha_before != EXPECTED_CANONICAL_FIXTURE_SHA256
    ):
        raise RuntimeError(f"canonical fixture SHA-256 mismatch before suite: {sys_sha_before}")

    vm_seed = args.vm_off_seed
    if vm_seed is None:
        vm_seed = out_dir / "vm-off-seed" / "vm-off-seed.dsk"
    vm_seed = vm_seed.resolve()
    _ensure_vm_off_seed_subprocess(args.system.resolve(), vm_seed)

    cases: list[tuple[str, str, str, str]] = [
        # VM on matrix
        ("vmon-01-standard", "equivalence", "standard", "on"),
        ("vmon-02-sheepstation-off", "equivalence", "sheepstation_off", "on"),
        ("vmon-03-sheepstation-veto", "equivalence", "sheepstation_veto", "on"),
        ("vmon-04-sheepstation-on", "equivalence", "sheepstation_on", "on"),
        ("vmon-05-fallback-hook", "equivalence", "sheepstation_fallback_hook", "on"),
        ("vmon-06-fallback-draw", "equivalence", "sheepstation_fallback_draw", "on"),
        ("vmon-07-mode-switch", "mode_switch", "sheepstation_on", "on"),
        ("vmon-08-restart-nb2", "restart_nb2", "sheepstation_on", "on"),
        # VM off-guest matrix
        ("vmoff-01-standard", "equivalence", "standard", "off-guest"),
        ("vmoff-02-sheepstation-off", "equivalence", "sheepstation_off", "off-guest"),
        ("vmoff-03-sheepstation-on", "equivalence", "sheepstation_on", "off-guest"),
        ("vmoff-04-fallback-hook", "equivalence", "sheepstation_fallback_hook", "off-guest"),
        ("vmoff-05-fallback-draw", "equivalence", "sheepstation_fallback_draw", "off-guest"),
    ]

    results: dict[str, dict[str, Any]] = {}
    stalled_attempts: list[dict[str, Any]] = []

    for slug, case_kind, arm, vm_mode in cases:
        if base.build_identity_for(binary) != expected_build_id:
            raise RuntimeError("emulator binary changed mid-suite")
        step_dir = out_dir / slug
        if args.resume and (step_dir / "result.json").is_file():
            existing = json.loads((step_dir / "result.json").read_text())
            if (
                existing.get("verdict") == "PASS"
                and existing.get("binary_build_id") == expected_build_id
            ):
                print(f"=== Reusing PASS {slug} ===", flush=True)
                results[slug] = existing
                continue

        max_attempts = max(1, int(args.max_boot_attempts))
        for attempt in range(1, max_attempts + 1):
            if step_dir.exists():
                shutil.rmtree(step_dir)
            print(
                f"\n=== Equivalence [{slug}] kind={case_kind} arm={arm} vm={vm_mode} "
                f"(attempt {attempt}/{max_attempts}) ===",
                flush=True,
            )
            case_mode = "1024x768" if case_kind == "mode_switch" else "640x480"
            cmd = [
                sys.executable,
                "-u",
                str(Path(__file__).resolve()),
                "--single-equiv-arm",
                arm,
                "--equiv-case-kind",
                case_kind,
                "--vm",
                vm_mode,
                "--mode",
                case_mode,
                "--system",
                str(args.system.resolve()),
                "--vm-off-seed",
                str(vm_seed),
                "--accel-probe-bin",
                str(args.accel_probe_bin.resolve()),
                "--artifacts-dir",
                str(step_dir),
            ]
            if args.keep_clones:
                cmd.append("--keep-clones")
            proc = subprocess.run(cmd)
            if proc.returncode == 0 and (step_dir / "result.json").is_file():
                results[slug] = json.loads((step_dir / "result.json").read_text())
                break
            boot_log_file = step_dir / "boot.log"
            boot_text = (
                boot_log_file.read_text(errors="replace")
                if boot_log_file.is_file()
                else ""
            )
            pre_finder_stall = (
                not (step_dir / "result.json").is_file() and "[READY]" not in boot_text
            )
            if attempt < max_attempts and pre_finder_stall:
                stall_dir = _unique_stall_dir(out_dir, f"stalled-{slug}")
                if step_dir.exists():
                    step_dir.rename(stall_dir)
                stalled_attempts.append(
                    {
                        "slug": slug,
                        "attempt": attempt,
                        "exit_code": proc.returncode,
                        "retained_dir": str(stall_dir),
                        "saw_aaud_spin": "61617564" in boot_text,
                    }
                )
                print(
                    f"WARN: pre-Finder stall on {slug} attempt {attempt}; retrying",
                    flush=True,
                )
                continue
            raise RuntimeError(f"equivalence case {slug} failed with rc={proc.returncode}")

    oracle_vmon = results["vmon-01-standard"]
    oracle_vmoff = results["vmoff-01-standard"]
    # Also confirm VM-on and VM-off Standard Display oracles themselves produce identical digests!
    _assert_digests_equal(oracle_vmon, oracle_vmoff, "vmoff-01-standard vs vmon-01-standard")
    for slug, res in results.items():
        oracle = oracle_vmon if res["vm_mode"] == "on" else oracle_vmoff
        _assert_digests_equal(oracle, res, slug)

    sys_sha_after = file_sha256(args.system.resolve())
    if sys_sha_after != sys_sha_before:
        raise RuntimeError(
            f"canonical system disk mutated! before={sys_sha_before} after={sys_sha_after}"
        )

    summary = {
        "schema_version": 1,
        "suite": "equivalence",
        "profile": PROFILE,
        "binary": str(binary),
        "binary_build_id": expected_build_id,
        "binary_sha256": expected_sha256,
        "accel_probe_bin": str(args.accel_probe_bin.resolve()),
        "accel_probe_sha256": file_sha256(args.accel_probe_bin.resolve()),
        "system_disk": str(args.system.resolve()),
        "system_sha256_before": sys_sha_before,
        "system_sha256_after": sys_sha_after,
        "vm_off_seed": str(vm_seed),
        "oracle_pixel_digest": oracle_vmon["accel_probe"]["pixel_digest"],
        "oracle_odd_stride_digest": oracle_vmon["accel_probe"]["odd_stride_digest"],
        "oracle_offscreen_big32_digest": oracle_vmon["accel_probe"]["offscreen_big32_digest"],
        "stalled_boot_attempts": stalled_attempts,
        "all_digests_bit_exact": True,
        "cases": results,
    }
    summary_path = out_dir / "equivalence_summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(
        f"\n=== EQUIVALENCE SUITE ALL PASS ({len(results)}/{len(cases)} boots bit-exact: "
        f"rgb24={summary['oracle_pixel_digest']['rgb24']} "
        f"raw32={summary['oracle_pixel_digest']['raw32']}) ===",
        flush=True,
    )
    print(f"Saved: {summary_path}", flush=True)
    return 0


def run_single_benchmark_arm(args: argparse.Namespace) -> int:
    """Run one 4-arm benchmark boot (standard, rage128, sheepstation_off, sheepstation_on)."""
    arm = args.single_bench_arm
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
    else:
        boot_source = args.system.resolve()
        vm_env_val = "0"
        expect_policy = vm_policy.GUEST_CONTROLLED
        disk_asks_vm = True

    exchange_disk: Path | None = None
    if args.workload == "quickdraw":
        exchange_disk = base.build_testout_disk(
            run_dir, args.baseline_probe_bin.resolve(), app_name="QdBaselineProbe"
        )

    extra_env: dict[str, str] = {
        **arm_display_env(arm),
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
        "arm": arm,
        "workload": args.workload,
        "requested_mode": f"{target_w}x{target_h}x32",
        "vm_mode": args.vm,
        "boot_source": str(boot_source),
        "verdict": "UNMEASURED",
    }

    try:
        bench_shutdown: dict[str, Any] | None = None
        slot_run_dir: Path | None = None
        with GuestSession(
            boot_source,
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=extra_env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            # The benchmark can include Finder navigation inside the timed interval.
            finder_shadow=False,
            admission_mode="shared",
            allow_exclusive_admission=True,
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", f"win/{target_w}/{target_h}"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                emu_pid, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = base.build_identity_for(binary_path)
                record["exact_lease_identity"] = {
                    "emu_pid": emu_pid,
                    "token": lease_token,
                    "lease": guest.lease_identity.to_dict(),
                }

                ready_timeout = 160.0 if args.vm == "on" else 80.0
                if not wait_for_desktop_fast_aaud(guest, ready_timeout):
                    raise RuntimeError(
                        f"Finder desktop readiness was not observed within {ready_timeout:.0f}s"
                    )
                time.sleep(3.0)

                endpoint = rpc.socket_path_from_log(guest.log_text())
                if endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")

                record["mode_setup"] = base.ensure_guest_mode(endpoint, target_w, target_h)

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
                    mount_deadline = time.monotonic() + 45.0
                    while time.monotonic() < mount_deadline:
                        if "[DISK-CLASSIC] MOUNTED " in guest.log_text():
                            break
                        time.sleep(0.3)
                    else:
                        raise RuntimeError("TestOut exchange disk did not mount within 45s")
                    finder.open_path(
                        driver,
                        ("TestOut",),
                        focus_desktop=True,
                        timeout=35.0,
                        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    )
                    launch_offset = len(guest.log_text())
                    finder.open_app(
                        driver,
                        "QdBaselineProbe",
                        parent_title="TestOut",
                        window_title="QD Baseline Ready",
                        timeout=35.0,
                    )

                    ready_deadline = time.monotonic() + 15.0
                    ready_match = None
                    while time.monotonic() < ready_deadline:
                        ready_match = base.QD_READY_RE.search(guest.log_text()[launch_offset:])
                        if ready_match is not None:
                            break
                        time.sleep(0.05)
                    if ready_match is None:
                        raise RuntimeError(
                            "QdBaselineProbe did not emit [APP] 'QD Baseline Ready' within 15s"
                        )
                    ready_ticks = int(ready_match.group(1))
                    time.sleep(0.15)

                with rpc.RpcClient.connect(endpoint, timeout=5.0) as pclient:
                    stats_before = base.parse_rpc_stats(
                        pclient.invoke_get_string(rpc.METHOD_GET_STATS)
                    )
                    phase_start_stats = phase_profile.request_and_wait(
                        pclient, phase_profile.PROFILE_START, "active"
                    )
                    rusage_before = base.sample_pid_rusage(emu_pid)

                    if args.workload == "quickdraw":
                        phase_offset = len(guest.log_text())
                        done_deadline = time.monotonic() + 30.0
                        last_send = 0.0
                        done_match = None
                        while time.monotonic() < done_deadline:
                            slice_text = guest.log_text()[phase_offset:]
                            done_match = base.QD_DONE_RE.search(slice_text)
                            if done_match is not None:
                                break
                            now = time.monotonic()
                            if (
                                (now - last_send) >= 2.0
                                and base.QD_RUNNING_RE.search(slice_text) is None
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
                        record["finder_workload"] = base.run_finder_workload(
                            driver, console, run_dir, target_w, target_h
                        )

                    rusage_after = base.sample_pid_rusage(emu_pid)
                    phase_stop_stats = phase_profile.request_and_wait(
                        pclient, phase_profile.PROFILE_STOP, "frozen"
                    )
                    frozen_phase = json.loads(phase_profile.read_frozen_profile(pclient))
                    stats_after = base.parse_rpc_stats(
                        pclient.invoke_get_string(rpc.METHOD_GET_STATS)
                    )

                if args.workload == "quickdraw":
                    console.capture(str(run_dir / "quickdraw-post.png"))
                    _, qd_cap_size = base._image_sha256(run_dir / "quickdraw-post.png")
                    if qd_cap_size != (target_w, target_h):
                        raise RuntimeError(
                            f"console size after QuickDraw {qd_cap_size} != ({target_w}, {target_h})"
                        )
                    quit_offset = len(guest.log_text())
                    quit_deadline = time.monotonic() + 15.0
                    last_quit_send = 0.0
                    finder_match = None
                    while time.monotonic() < quit_deadline:
                        finder_match = base.FINDER_RETURN_RE.search(guest.log_text()[quit_offset:])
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

                record["phase_rusage"] = base.delta_rusage(rusage_before, rusage_after)
                record["pre_shutdown_rusage"] = base.sample_pid_rusage(emu_pid)
                record["phase_rpc_stats_delta"] = base.delta_rpc_stats(stats_before, stats_after)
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

                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                bench_shutdown = guest.shutdown(timeout=90.0)
                record["shutdown"] = bench_shutdown
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, run_dir)
                _terminate_bound_lease_if_unclean(guest, slot_run_dir, bench_shutdown, invocation_start)
    finally:
        if not args.keep_clones:
            clone_disk.unlink(missing_ok=True)

    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch_fields = nw_mod.key_value_file(run_dir / "launch")
    record["launch_binary_build_id"] = launch_fields.get("binary_build_id")
    record["boot_sig"] = launch_fields.get("boot_sig")
    if record["launch_binary_build_id"] != record["binary_build_id"]:
        raise RuntimeError("launch binary_build_id mismatch")

    if not base.ARCH_FINAL_RE.findall(boot_log) or not base.SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing v02.28 Coherent Memory or osVersion=0x0922 witness")

    vm_ev = vm_policy.read(boot_log)
    vm_fails = vm_policy.policy_failures(
        boot_log, expect=expect_policy, disk_asks_for_vm=disk_asks_vm
    )
    record["vm_policy"] = vm_ev.to_dict()
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")

    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = {
        **dserr.to_dict(),
        "samples_count": len(dserr.samples),
        "transitions": base.dserr_transitions(dserr.samples),
    }
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest error or crash detected: dserr={record['dserr']}")

    fp = fast_path.receipts(boot_log, runner="qd-accel-bench")
    ss_fp_out = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
    ).strip()
    record["fastpath"] = {**fp, "ss_fastpath_cli": ss_fp_out}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")

    counters = base.parse_boot_counters(boot_log)
    qd2d = parse_qd2d_counters(boot_log)
    record["counters"] = counters
    record["qd2d"] = qd2d
    record["adapter_witness"] = verify_arm_adapter_witness(
        arm, boot_log, counters, qd2d, args.workload
    )

    if exchange_disk is not None:
        journal = base.read_testout_journal(exchange_disk, run_dir)
        (run_dir / "qd_baseline.txt").write_text(journal)
        # Standard, SheepStation(off), and SheepStation(on) all map BAR0 at 0x81000000.
        parse_arm_kind = "rage128" if arm == "rage128" else "standard"
        record["quickdraw_probe"] = base.parse_qd_journal(
            journal, expected_w=target_w, expected_h=target_h, arm=parse_arm_kind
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
        raise RuntimeError(f"unclean shutdown: {sd}")

    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    qd_info = ""
    if "quickdraw_probe" in record:
        qp = record["quickdraw_probe"]
        qd_info = f" qd_ticks={qp['total_ticks']}(fill={qp['fill_ticks']},copy={qp['copy_ticks']})"
    print(
        f"PASS [{arm} {args.workload} {args.mode} vm={args.vm}]: "
        f"phase_insns={record['phase_rusage']['ri_instructions']:,}{qd_info} "
        f"total_insns={record['pre_shutdown_rusage']['ri_instructions']:,} "
        f"fastpath={fp.get('jitFastPathState')} dserr={dserr.status}",
        flush=True,
    )
    return 0


def score_benchmark_cell(
    *,
    workload: str,
    vm_mode: str,
    runs_by_arm: dict[str, list[dict[str, Any]]],
) -> dict[str, Any]:
    """Evaluate pre-registered Gate 1 thresholds from SHEEPSTATION-DISPLAY-W1-BASELINE.md."""
    metrics = {
        "phase_ri_instructions": lambda r: r["phase_rusage"]["ri_instructions"],
        "phase_ri_cycles": lambda r: r["phase_rusage"]["ri_cycles"],
        "phase_cpu_s": lambda r: r["phase_rusage"]["ri_cpu_s"],
        "phase_wall_s": lambda r: r["phase_rusage"]["wall_s"],
        "total_ri_instructions": lambda r: r["pre_shutdown_rusage"]["ri_instructions"],
        "ready_blocks": lambda r: r["counters"].get("ready_work", {}).get("blocks"),
        "post_ready_ilookup_hits": lambda r: r["counters"].get("ilookup_post_ready_delta", {}).get("total_hits"),
        "qd_fill_ticks": lambda r: r.get("quickdraw_probe", {}).get("fill_ticks"),
        "qd_copy_ticks": lambda r: r.get("quickdraw_probe", {}).get("copy_ticks"),
        "qd_total_ticks": lambda r: r.get("quickdraw_probe", {}).get("total_ticks"),
    }

    arm_stats: dict[str, dict[str, Any]] = {}
    for arm, arm_runs in runs_by_arm.items():
        if not arm_runs:
            continue
        arm_stats[arm] = {}
        for mname, getter in metrics.items():
            s = base.summarize_metric(base._metric_values(arm_runs, getter))
            if s is not None:
                arm_stats[arm][mname] = s

    comparisons: dict[str, dict[str, Any]] = {}
    std_runs = runs_by_arm.get("standard", [])
    for target_arm in ("rage128", "sheepstation_off", "sheepstation_on"):
        t_runs = runs_by_arm.get(target_arm, [])
        if not std_runs or not t_runs:
            continue
        comp_key = f"{target_arm}_vs_standard"
        comparisons[comp_key] = {}
        for mname, getter in metrics.items():
            s_c = arm_stats.get("standard", {}).get(mname)
            s_t = arm_stats.get(target_arm, {}).get(mname)
            if not s_c or not s_t or not s_c["mean"]:
                continue
            c_vals = base._metric_values(std_runs, getter)
            t_vals = base._metric_values(t_runs, getter)
            pair_deltas_pct = []
            pair_deltas_abs = []
            for cv, tv in zip(c_vals, t_vals):
                if cv:
                    pair_deltas_pct.append(round((tv - cv) / cv * 100.0, 3))
                    pair_deltas_abs.append(round(tv - cv, 3))
            comparisons[comp_key][mname] = {
                "standard_mean": s_c["mean"],
                "target_mean": s_t["mean"],
                "standard_mad": s_c["mad"],
                "target_mad": s_t["mad"],
                "delta_abs": round(s_t["mean"] - s_c["mean"], 3),
                "delta_pct": round((s_t["mean"] - s_c["mean"]) / s_c["mean"] * 100.0, 3),
                "pair_deltas_pct": pair_deltas_pct,
                "pair_deltas_abs": pair_deltas_abs,
                "max_arm_cv_pct": max(s_c["cv_pct"], s_t["cv_pct"]),
                "max_arm_mad_pct": max(s_c["mad_pct"], s_t["mad_pct"]),
            }

    gate1_checks: dict[str, dict[str, Any]] = {}
    on_comp = comparisons.get("sheepstation_on_vs_standard", {})
    off_comp = comparisons.get("sheepstation_off_vs_standard", {})

    if workload == "quickdraw" and on_comp:
        pri = on_comp["phase_ri_instructions"]
        qtt = on_comp["qd_total_ticks"]
        qft = on_comp["qd_fill_ticks"]
        qct = on_comp["qd_copy_ticks"]
        gate1_checks["qd_mean_phase_ri_saving"] = {
            "pass": pri["delta_pct"] <= -50.0 and pri["delta_abs"] <= -12_000_000_000,
            "delta_pct": pri["delta_pct"],
            "delta_abs": pri["delta_abs"],
            "threshold": "<= -50.0% and <= -12.0B",
        }
        gate1_checks["qd_every_pair_phase_ri_saving"] = {
            "pass": all(p <= -45.0 for p in pri["pair_deltas_pct"])
            and all(a <= -11_000_000_000 for a in pri["pair_deltas_abs"]),
            "pair_deltas_pct": pri["pair_deltas_pct"],
            "pair_deltas_abs": pri["pair_deltas_abs"],
            "threshold": "every pair <= -45.0% and <= -11.0B",
        }
        gate1_checks["qd_guest_ticks_saving"] = {
            "pass": qtt["delta_pct"] <= -50.0
            and qtt["delta_abs"] <= -22.0
            and qft["delta_abs"] <= -15.0
            and qct["delta_abs"] <= -7.0,
            "total_delta_pct": qtt["delta_pct"],
            "total_delta_abs": qtt["delta_abs"],
            "fill_delta_abs": qft["delta_abs"],
            "copy_delta_abs": qct["delta_abs"],
            "threshold": "total <= -50.0% and <= -22.0 ticks (fill <= -15.0, copy <= -7.0)",
        }
        if off_comp and "phase_ri_instructions" in off_comp:
            off_pri = off_comp["phase_ri_instructions"]
            gate1_checks["qd_accel_off_neutrality"] = {
                "pass": abs(off_pri["delta_pct"]) <= 2.0,
                "delta_pct": off_pri["delta_pct"],
                "threshold": "within +-2.0% of Standard Display",
            }

    elif workload == "finder" and on_comp:
        pri = on_comp["phase_ri_instructions"]
        rblk = on_comp["ready_blocks"]
        tri = on_comp["total_ri_instructions"]
        ilk = on_comp["post_ready_ilookup_hits"]
        if vm_mode == "on":
            gate1_checks["finder_vmon_phase_ri_non_regression"] = {
                "pass": pri["delta_pct"] <= 3.5
                and all(p <= 5.0 for p in pri["pair_deltas_pct"]),
                "delta_pct": pri["delta_pct"],
                "delta_abs": pri["delta_abs"],
                "pair_deltas_pct": pri["pair_deltas_pct"],
                "threshold": "mean <= +3.5% (W1 shared ref <= +6.2B on 177B) and every pair <= +5.0%",
            }
            gate1_checks["finder_vmon_auxiliary_non_regression"] = {
                "pass": ilk["delta_pct"] <= 5.0
                and rblk["delta_pct"] <= 5.0
                and tri["delta_pct"] <= 5.0,
                "ilookup_delta_pct": ilk["delta_pct"],
                "ready_blocks_delta_pct": rblk["delta_pct"],
                "total_ri_delta_pct": tri["delta_pct"],
                "threshold": "post_ready_ilookup, ready_blocks, total_ri each <= +5.0%",
            }
        else:
            paired_mean_pct = (
                round(sum(pri["pair_deltas_pct"]) / len(pri["pair_deltas_pct"]), 3)
                if pri["pair_deltas_pct"]
                else pri["delta_pct"]
            )
            gate1_checks["finder_vmoff_non_regression"] = {
                "pass": paired_mean_pct <= 5.0 and rblk["delta_pct"] <= 5.0,
                "paired_mean_phase_ri_delta_pct": paired_mean_pct,
                "phase_ri_delta_pct": pri["delta_pct"],
                "pair_deltas_pct": pri["pair_deltas_pct"],
                "ready_blocks_delta_pct": rblk["delta_pct"],
                "threshold": "paired mean phase_ri <= +5.0% and ready_blocks <= +5.0%",
            }
        if off_comp and "phase_ri_instructions" in off_comp:
            off_pri = off_comp["phase_ri_instructions"]
            off_bound = 3.5 if vm_mode == "on" else 5.0
            gate1_checks["finder_accel_off_neutrality"] = {
                "pass": abs(off_pri["delta_pct"]) <= off_bound,
                "delta_pct": off_pri["delta_pct"],
                "threshold": f"within +-{off_bound:.1f}% of Standard Display",
            }

    all_gate1_pass = bool(gate1_checks) and all(c["pass"] for c in gate1_checks.values())
    return {
        "arm_stats": arm_stats,
        "comparisons": comparisons,
        "gate1_checks": gate1_checks,
        "gate1_cell_pass": all_gate1_pass,
    }


def run_benchmark_cell_campaign(
    args: argparse.Namespace,
    *,
    workload: str,
    mode: str,
    vm_mode: str,
    cell_dir: Path,
    vm_seed: Path | None,
    expected_build_id: str,
    expected_sha256: str,
) -> dict[str, Any]:
    cell_dir = cell_dir.resolve()
    cell_dir.mkdir(parents=True, exist_ok=True)
    binary = (SHEEPSHAVER / "src" / "Unix" / "SheepShaver").resolve()

    schedule_tokens = [tok.strip().upper() for tok in args.schedule.split(",") if tok.strip()]
    if not schedule_tokens or any(tok not in SCHEDULE_TOKEN_MAP for tok in schedule_tokens):
        raise ValueError(
            f"--schedule must be comma-separated C/R/O/T tokens, got {args.schedule!r}"
        )

    runs_by_arm: dict[str, list[dict[str, Any]]] = {a: [] for a in ALL_BENCH_ARMS}
    all_runs: list[dict[str, Any]] = []
    stalled_boot_attempts: list[dict[str, Any]] = []

    for idx, tok in enumerate(schedule_tokens, 1):
        if base.build_identity_for(binary) != expected_build_id or file_sha256(binary) != expected_sha256:
            raise RuntimeError(f"emulator binary changed mid-campaign before slot {idx}")
        arm = SCHEDULE_TOKEN_MAP[tok]
        step_dir = cell_dir / f"run-{idx:02d}-{tok}-{arm}"
        if args.resume and (step_dir / "result.json").is_file():
            existing = json.loads((step_dir / "result.json").read_text())
            if (
                existing.get("verdict") == "PASS"
                and existing.get("binary_build_id") == expected_build_id
            ):
                print(
                    f"=== [{cell_dir.name} {idx}/{len(schedule_tokens)}] reusing PASS {step_dir.name} ===",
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
            "--single-bench-arm",
            arm,
            "--system",
            str(args.system.resolve()),
            "--baseline-probe-bin",
            str(args.baseline_probe_bin.resolve()),
            "--workload",
            workload,
            "--mode",
            mode,
            "--vm",
            vm_mode,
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
                f"\n=== [{cell_dir.name} {idx}/{len(schedule_tokens)}] arm={tok} ({arm}) "
                f"workload={workload} mode={mode} vm={vm_mode} "
                f"(attempt {attempt}/{max_attempts}) ===",
                flush=True,
            )
            run_cmd = (
                [
                    "bash",
                    str(TOOLS / "ns-boot-lock.sh"),
                    "exclusive",
                    "--purpose",
                    f"w2-qd-accel {cell_dir.name} slot {idx} {arm} attempt {attempt}",
                    "--",
                    *cmd,
                ]
                if getattr(args, "per_attempt_exclusive", False)
                else cmd
            )
            proc = subprocess.run(run_cmd)
            if getattr(args, "per_attempt_exclusive", False):
                time.sleep(1.0)
            if proc.returncode == 0:
                break
            boot_log_file = step_dir / "boot.log"
            boot_text = (
                boot_log_file.read_text(errors="replace")
                if boot_log_file.is_file()
                else ""
            )
            pre_finder_stall = (
                not (step_dir / "result.json").is_file() and "[READY]" not in boot_text
            )
            if attempt < max_attempts and pre_finder_stall:
                stall_dir = _unique_stall_dir(cell_dir, f"stalled-run-{idx:02d}-{tok}-{arm}")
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
                    f"WARN: pre-Finder stall on {arm} attempt {attempt}; retained at {stall_dir} and retrying",
                    flush=True,
                )
                continue
            raise RuntimeError(f"run {idx} ({tok}={arm}) failed with exit code {proc.returncode}")

        res = json.loads((step_dir / "result.json").read_text())
        if res.get("binary_build_id") != expected_build_id:
            raise RuntimeError("child binary_build_id diverged from campaign binary_build_id")
        runs_by_arm[arm].append(res)
        all_runs.append(res)

    scored = score_benchmark_cell(
        workload=workload, vm_mode=vm_mode, runs_by_arm=runs_by_arm
    )
    summary = {
        "schema_version": 1,
        "profile": PROFILE,
        "workload": workload,
        "mode": f"{mode}x32",
        "vm_mode": vm_mode,
        "schedule": schedule_tokens,
        "binary": str(binary),
        "binary_build_id": expected_build_id,
        "binary_sha256": expected_sha256,
        "source_system": str(args.system.resolve()),
        "vm_off_seed": (
            all_runs[0].get("boot_source")
            if (vm_mode == "off-guest" and all_runs)
            else (str(vm_seed) if vm_seed is not None else None)
        ),
        "stalled_boot_attempts": stalled_boot_attempts,
        **scored,
        "runs": all_runs,
    }
    summary_path = cell_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")

    on_vs_std = scored["comparisons"].get("sheepstation_on_vs_standard", {}).get(
        "phase_ri_instructions"
    )
    off_vs_std = scored["comparisons"].get("sheepstation_off_vs_standard", {}).get(
        "phase_ri_instructions"
    )
    rage_vs_std = scored["comparisons"].get("rage128_vs_standard", {}).get(
        "phase_ri_instructions"
    )
    print(
        f"\n=== Cell Summary ({workload} {mode}x32 vm={vm_mode}) Gate1={scored['gate1_cell_pass']} ===",
        flush=True,
    )
    if on_vs_std:
        print(
            f"  SheepStation(on)  vs Standard: {on_vs_std['delta_pct']:+.2f}% "
            f"(pairs={on_vs_std['pair_deltas_pct']})",
            flush=True,
        )
    if off_vs_std:
        print(
            f"  SheepStation(off) vs Standard: {off_vs_std['delta_pct']:+.2f}%",
            flush=True,
        )
    if rage_vs_std:
        print(
            f"  ATI Rage 128 Pro  vs Standard: {rage_vs_std['delta_pct']:+.2f}%",
            flush=True,
        )
    for cname, cval in scored["gate1_checks"].items():
        print(f"  Gate1 [{cname}]: pass={cval['pass']} ({cval})", flush=True)
    return summary


def run_benchmark_suite(args: argparse.Namespace) -> int:
    out_dir = args.artifacts_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    binary = (SHEEPSHAVER / "src" / "Unix" / "SheepShaver").resolve()
    expected_build_id = base.build_identity_for(binary)
    expected_sha256 = file_sha256(binary)

    sys_sha_before = file_sha256(args.system.resolve())
    if (
        args.system.resolve() == DEFAULT_SYSTEM.resolve()
        and sys_sha_before != EXPECTED_CANONICAL_FIXTURE_SHA256
    ):
        raise RuntimeError(f"canonical fixture SHA-256 mismatch before benchmarks: {sys_sha_before}")

    workloads = [args.workload] if args.workload != "all" else ["quickdraw", "finder"]
    modes = [args.mode] if args.mode != "all" else ["640x480", "1024x768"]
    vms = [args.vm] if args.vm != "all" else ["on", "off-guest"]

    vm_seed = args.vm_off_seed
    if "off-guest" in vms:
        if vm_seed is None:
            vm_seed = out_dir / "vm-off-seed" / "vm-off-seed.dsk"
        vm_seed = vm_seed.resolve()
        _ensure_vm_off_seed_subprocess(args.system.resolve(), vm_seed)

    cells: dict[str, dict[str, Any]] = {}
    for wl in workloads:
        wl_tag = "qd" if wl == "quickdraw" else "finder"
        for md in modes:
            for vm in vms:
                vm_tag = "vmon" if vm == "on" else "vmoff"
                cell_slug = f"{wl_tag}-{md}-{vm_tag}"
                cells[cell_slug] = run_benchmark_cell_campaign(
                    args,
                    workload=wl,
                    mode=md,
                    vm_mode=vm,
                    cell_dir=out_dir / cell_slug,
                    vm_seed=vm_seed if vm == "off-guest" else None,
                    expected_build_id=expected_build_id,
                    expected_sha256=expected_sha256,
                )

    sys_sha_after = file_sha256(args.system.resolve())
    if sys_sha_after != sys_sha_before:
        raise RuntimeError(
            f"canonical system disk mutated! before={sys_sha_before} after={sys_sha_after}"
        )

    all_pass = all(c["gate1_cell_pass"] for c in cells.values())
    master = {
        "schema_version": 1,
        "suite": "benchmark",
        "profile": PROFILE,
        "binary": str(binary),
        "binary_build_id": expected_build_id,
        "binary_sha256": expected_sha256,
        "baseline_probe_bin": str(args.baseline_probe_bin.resolve()),
        "baseline_probe_sha256": file_sha256(args.baseline_probe_bin.resolve()),
        "system_disk": str(args.system.resolve()),
        "system_sha256_before": sys_sha_before,
        "system_sha256_after": sys_sha_after,
        "vm_off_seed": str(vm_seed) if vm_seed is not None else None,
        "gate1_overall_pass": all_pass,
        "cells": {
            slug: {
                "workload": c["workload"],
                "mode": c["mode"],
                "vm_mode": c["vm_mode"],
                "vm_off_seed": c.get("vm_off_seed"),
                "gate1_cell_pass": c["gate1_cell_pass"],
                "gate1_checks": c["gate1_checks"],
                "comparisons": c["comparisons"],
                "arm_stats": c["arm_stats"],
            }
            for slug, c in cells.items()
        },
    }
    master_path = out_dir / "benchmark_summary.json"
    master_path.write_text(json.dumps(master, indent=2, sort_keys=True) + "\n")
    print(f"\n=== BENCHMARK SUITE COMPLETE: gate1_overall_pass={all_pass} ===", flush=True)
    print(f"Saved: {master_path}", flush=True)
    if not all_pass and not getattr(args, "no_fail_on_gate", False):
        raise RuntimeError(f"one or more Gate 1 cells failed thresholds; inspect {master_path}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--suite", choices=("equivalence", "benchmark", "all"), default="all")
    p.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    p.add_argument("--baseline-probe-bin", type=Path, default=DEFAULT_BASELINE_PROBE_BIN)
    p.add_argument("--accel-probe-bin", type=Path, default=DEFAULT_ACCEL_PROBE_BIN)
    p.add_argument("--workload", choices=("quickdraw", "finder", "all"), default="all")
    p.add_argument("--mode", choices=("640x480", "1024x768", "all"), default="all")
    p.add_argument("--vm", choices=("on", "off-guest", "all"), default="all")
    p.add_argument("--vm-off-seed", type=Path, default=None)
    p.add_argument("--schedule", default="C,R,O,T,C,R,O,T")
    p.add_argument("--max-boot-attempts", type=int, default=10)
    p.add_argument("--resume", action="store_true")
    p.add_argument("--prepare-vm-off-seed-only", action="store_true")
    p.add_argument("--single-equiv-arm", default=None)
    p.add_argument(
        "--equiv-case-kind",
        choices=("equivalence", "mode_switch", "restart_nb2"),
        default="equivalence",
    )
    p.add_argument("--single-bench-arm", choices=ALL_BENCH_ARMS, default=None)
    p.add_argument(
        "--artifacts-dir",
        type=Path,
        default=Path(tempfile.gettempdir()) / f"w2-qd-accel-{time.strftime('%Y%m%d-%H%M%S')}",
    )
    p.add_argument("--keep-clones", action="store_true")
    p.add_argument("--no-fail-on-gate", action="store_true")
    p.add_argument("--per-attempt-exclusive", action="store_true")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if not args.system.is_file():
        print(f"INCONCLUSIVE: system disk absent: {args.system}", file=sys.stderr)
        return 4
    if args.prepare_vm_off_seed_only:
        if args.vm_off_seed is None:
            raise RuntimeError("--prepare-vm-off-seed-only requires --vm-off-seed")
        vm_seed = args.vm_off_seed.resolve()
        prepare_symmetric_vm_off_seed(
            args.system.resolve(), vm_seed, vm_seed.parent / "prepare-run"
        )
        return 0
    if args.single_equiv_arm is not None:
        run_single_equivalence_case(
            case_kind=args.equiv_case_kind,
            arm=args.single_equiv_arm,
            vm_mode=args.vm,
            mode=args.mode,
            system_disk=args.system,
            vm_off_seed=args.vm_off_seed,
            accel_probe_bin=args.accel_probe_bin,
            run_dir=args.artifacts_dir,
            keep_clones=args.keep_clones,
        )
        return 0
    if args.single_bench_arm is not None:
        return run_single_benchmark_arm(args)
    if args.suite in ("equivalence", "all") and not args.accel_probe_bin.is_file():
        print(f"INCONCLUSIVE: QdAccelProbe absent: {args.accel_probe_bin}", file=sys.stderr)
        return 4
    if args.suite in ("benchmark", "all") and not args.baseline_probe_bin.is_file():
        print(f"INCONCLUSIVE: QdBaselineProbe absent: {args.baseline_probe_bin}", file=sys.stderr)
        return 4
    if args.suite == "equivalence":
        return run_equivalence_suite(args)
    if args.suite == "benchmark":
        return run_benchmark_suite(args)
    rc_eq = run_equivalence_suite(args)
    if rc_eq != 0:
        return rc_eq
    return run_benchmark_suite(args)


if __name__ == "__main__":
    raise SystemExit(main())
