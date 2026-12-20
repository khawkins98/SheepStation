#!/usr/bin/env python3
"""Phase 2 SheepStation Display mode catalogue & transactional SDL3 recovery matrix.

Executes live end-to-end qualification on newworld-native-product-v0228 (Mac OS
9.2.2 + ROM v02.28, Coherent Memory) under shared host-boot admission using
private clones of an installed 9.2.2 disk (never modifying the source fixture)
and standalone Retro68 ModeQualProbe:

  - Resolutions: 640x480, 800x600, 1024x768, widescreen 1280x800, and configured
    non-catalogue 960x600 (--screen win/960/600), across guest VM on and VM off.
  - Depths, palette & gamma: advertised 8/16/32-bit depths, 8-bit CLUT
    cscSetEntries/cscGetEntries round-trip (plus 16-bit direct-mode refusal),
    and cscSetGamma/cscGetGamma halved ramp + host VNC RGB witness + linear restore.
  - Guest PixMap + BAR0 + hit targets: verifies Display Manager mode ID,
    GetMainDevice() gdRect/gdMode, PixMap baseAddr/bounds/rowBytes/pixelSize,
    QuickDraw GetCPixel + raw BAR0 framebuffer bytes, VNC PNG 4-quadrant visual
    pattern, cursor alignment (RPC cursor_point + hardware cursor counters), and
    4-corner pointer hit targets after mode changes.
  - Host RPC transaction lifecycle: Accept (nearest-fit action=1 & explicit
    action=4 -> action=2), Cancel (action=3), Timeout expiry, Stale guest-state
    revalidation refusal (error=-4), Unoffered size refusal (error=-5), Follow
    Window (RPC_METHOD_DISPLAY_SIZE), Rapid Resize burst across cooldown,
    Fullscreen (RPC_METHOD_SET_FULLSCREEN), and Seamless (RPC_METHOD_SET_SEAMLESS).
  - Transactional SDL3 reopen recovery: NS_VIDEO_REOPEN_FAIL_TEST single failure
    (1280x800:once -> recovers to prior 1024x768x32 without exit(), subsequent
    retry succeeds) and double failure (1440x900:twice -> recovers to safe
    640x480x32 fallback without exit(), clean shutdown, and valid cold next boot).
  - Same-PID Finder Special -> Restart: verifies identical emu_pid/start/rundir
    across Cuda RESET into Gen-2 READY and post-Restart mode switching with
    monotonic modeGeneration.
  - Standard Display inertness control: NS_SHEEPSTATION_DISPLAY=0 publishes
    NewSheep Virtual Display without SheepStation,display-caps or [SHEEPSTATION-*].
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import os
from pathlib import Path
import re
import shutil
import signal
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
SHEEP = TOOLS / "sheep"
BUILD_IDENTITY = TOOLS / "build-identity"
SS_FASTPATH = TOOLS / "ss-fastpath.py"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk")
DEFAULT_PROBE = SHEEPSHAVER / "build" / "mode-qual-probe" / "ModeQualProbe.bin"
PROFILE = "newworld-native-product-v0228"

if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from sheeplib.dumps import dumps_root  # noqa: E402

DEFAULT_ARTIFACTS = dumps_root() / "w2-mode-qual-20261220"

from run_ati_video import wait_for_desktop  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    menus,
    native_nvram,
    newworld,
    observe,
    rpc,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, _has_reset_ack, file_sha256  # noqa: E402

RPC_METHOD_GET_STATS = 14
RPC_METHOD_DISPLAY_SIZE = 30
RPC_METHOD_DISPLAY_RESIZE = 45
RPC_METHOD_SET_SEAMLESS = 67
RPC_METHOD_GET_SEAMLESS = 68

STANDARD_DISPLAY_ENV = dict.fromkeys((
    "NS_M18_DEV_ATI",
    "NS_M18_ATI_APERTURES",
    "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D",
    "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
    "NS_M18_RAGE128PS_FINDER_HOSTDATA",
    "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
), "0")

ARCH_V0228_RE = re.compile(
    r"^\[ARCHITECTURE\] architecture=coherent\b.*\brom=v02\.28\b", re.M,
)
SYSV_0922_RE = re.compile(r"^\[SYSV\] osVersion=0x0922\b", re.I | re.M)
STANDARD_SCANOUT_RE = re.compile(
    r"^\[M11-FB\] aperture mapped: .*\(NewSheep display, quiet\)$", re.M,
)
SHEEPSTATION_OF_RE = re.compile(
    r"^\[SHEEPSTATION-DISPLAY\] authored OF identity on \S+: model=SheepStation,Display\b",
    re.M,
)
NDRV_VSL_RE = re.compile(
    r"^\[VIDEO-NDRV\] guest service stats.*?\binstalled=(\d+)\b.*?"
    r"guestVSLDo=\{calls=(\d+) errors=(\d+) last=(-?\d+)\}",
    re.M,
)
REOPEN_RECOVERY_RE = re.compile(
    r"^\[VIDEO-REOPEN-RECOVERY\] reopen failed for target=(\d+x\d+)\(([^)]*)\); "
    r"recovered=([A-Za-z0-9_]+) active=(\d+x\d+)\(([^)]*)\)$",
    re.M,
)
MQ_TITLE_RE = re.compile(
    r"^\[APP\] frontApp='ModeQualProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(MQ (Ready|Hits|GammaHalf|GammaLin|Fail) #(\d+) (\d+)x(\d+)x(\d+))' ticks=(\d+)$",
    re.M,
)
MODE_SAMPLE_RE = re.compile(
    r"^PASS MODE_SAMPLE step=(\d+) reason=(\S+) mode=(\d+)x(\d+)x(\d+) "
    r"id=(0x[0-9a-fA-F]+) depthMode=(0x[0-9a-fA-F]+) stride=(\d+) "
    r"base=(0x[0-9a-fA-F]+) bounds=([-0-9,]+) layout=1 neg=1 qd=1 bar0=1 "
    r"targets=\((\d+),(\d+)\),\((\d+),(\d+)\),\((\d+),(\d+)\),\((\d+),(\d+)\)$",
    re.M,
)

ALL_LEGS = (
    "core_vm_on",
    "core_vm_off",
    "custom_vm_on",
    "custom_vm_off",
    "reopen_once_vm_on",
    "reopen_once_vm_off",
    "reopen_fallback_nextboot",
    "fullscreen_seamless_vm_on",
    "finder_restart_vm_on",
    "standard_control_vm_on",
)


class FatalHarnessError(RuntimeError):
    """Non-scored harness/lease identity failure (FATAL-HARNESS)."""


class PreReadyAaudStallError(RuntimeError):
    """Pre-Finder VM-off Apple Audio Extension ('aaud') 68kPC=22000407 startup race."""


def exact_lease_identity(
    run_dir: Path,
    *,
    min_start: int | None = None,
    require_live: bool = True,
) -> tuple[int, str]:
    """Bind run identity strictly to the slot lease file, never scraped log text."""
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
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
        raise FatalHarnessError(f"FATAL-HARNESS: slot lease lacks exact identity: {lease}")
    emu_pid = int(raw)
    start_ts = int(start)
    if min_start is not None and start_ts < min_start:
        raise FatalHarnessError(
            f"FATAL-HARNESS: stale slot lease start={start_ts} < floor={min_start}"
        )
    if require_live:
        try:
            os.kill(emu_pid, 0)
        except OSError as exc:
            raise FatalHarnessError(
                f"FATAL-HARNESS: lease emu_pid={emu_pid} is not alive: {exc}"
            ) from exc
    return emu_pid, f"{start_ts}:{run_dir.name}"


def verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict[str, Any]:
    emu_pid, start_token = exact_lease_identity(
        run_dir, min_start=start_floor, require_live=True,
    )
    start_str, run_name = start_token.split(":", 1)
    return {
        "emu_pid": emu_pid,
        "start_token": start_token,
        "start_epoch": int(start_str),
        "rundir": str(run_dir),
        "run_name": run_name,
    }


def compute_binary_build_id(binary_path: Path, launch_record: Path) -> str:
    if launch_record.is_file():
        kv = newworld.key_value_file(launch_record)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(BUILD_IDENTITY), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    token = proc.stdout.strip().split()[0]
    if not token.startswith("macho-loaded-v1:"):
        raise FatalHarnessError(f"FATAL-HARNESS: invalid binary_build_id {token!r}")
    return token


def run_ss_fastpath_tool(boot_log: Path) -> dict[str, Any]:
    proc = subprocess.run(
        [sys.executable, str(SS_FASTPATH), str(boot_log)],
        capture_output=True, text=True, check=False,
    )
    return {
        "returncode": proc.returncode,
        "stdout": proc.stdout.strip(),
        "stderr": proc.stderr.strip(),
    }


def wait_for_desktop_or_aaud_stall(
    guard: Any,
    timeout: float,
    *,
    detect_aaud_stall: bool,
) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            text = guard.read_text(guard.identity.run_dir / "boot.log")
            lines = text.splitlines()
            if any(
                line.startswith("[READY] desktop settled frontApp='Finder' ")
                and "modal=0" in line
                for line in lines
            ):
                return True
            if (
                detect_aaud_stall
                and "68kPC(r24)=22000407" in text
                and "61617564" in text
                and (
                    "[ALARM] boot stalled" in text
                    or "sampled 4 consecutive heartbeats" in text
                )
            ):
                raise PreReadyAaudStallError(
                    "pre-Finder Apple Audio Extension ('aaud') spin at 68kPC=22000407"
                )
        except FileNotFoundError:
            pass
        time.sleep(1.5)
    return False


def build_mode_testout_disk(
    work: Path,
    probe_bin: Path,
    *,
    init_mode: str,
) -> Path:
    tools = {name: shutil.which(name) for name in ("hformat", "hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    if not probe_bin.is_file():
        raise FileNotFoundError(f"missing ModeQualProbe binary at {probe_bin}")

    work.mkdir(parents=True, exist_ok=True)
    bare = work / "testout.hfs"
    wrapped = work / "testout.dsk"
    wrapped.unlink(missing_ok=True)
    with bare.open("wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    fmt = subprocess.run(
        [str(tools["hformat"]), "-f", "-l", "TestOut", str(bare)],
        text=True, capture_output=True,
    )
    if fmt.returncode != 0:
        raise RuntimeError(f"hformat failed: {fmt.stdout}{fmt.stderr}")
    with bare.open("r+b") as fh:
        fh.write(b"LK")

    init_file = work / "init_cfg.txt"
    init_file.write_text(init_mode + "\n", encoding="ascii")

    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(bare)], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount failed: {mnt.stdout}{mnt.stderr}")
    try:
        for cmd in (
            [str(tools["hcopy"]), "-m", str(probe_bin), ":ModeQualProbe"],
            [str(tools["hcopy"]), "-r", str(init_file), ":init_cfg.txt"],
        ):
            cp = subprocess.run(cmd, env=env, text=True, capture_output=True)
            if cp.returncode != 0:
                raise RuntimeError(f"hcopy failed ({cmd}): {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)

    wrap = subprocess.run(
        [str(SHEEP), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    bare.unlink(missing_ok=True)
    return wrapped


def read_testout_file(disk: Path, work: Path, filename: str) -> str:
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    hfs_home = work / f"hfs-read-{filename}"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    out_path = work / filename
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-r", f":{filename}", str(out_path)],
            env=env, text=True, capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy :{filename} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return out_path.read_text(encoding="utf-8", errors="replace")


def rpc_display_resize(
    client: rpc.RpcClient,
    action: int,
    ticket: int = 0,
    width: int = 0,
    height: int = 0,
) -> dict[str, Any]:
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


def rpc_display_size(client: rpc.RpcClient, width: int, height: int) -> None:
    client.invoke_int32_pair(RPC_METHOD_DISPLAY_SIZE, int(width), int(height))


def rpc_set_seamless(client: rpc.RpcClient, want: int) -> dict[str, Any]:
    frame = (
        struct.pack("!2i", rpc.RPC_MESSAGE_START, RPC_METHOD_SET_SEAMLESS)
        + struct.pack("!2i", rpc.RPC_TYPE_INT32, int(want))
        + struct.pack("!i", rpc.RPC_MESSAGE_END)
    )
    return json.loads(client._invoke_string_frame(RPC_METHOD_SET_SEAMLESS, frame))


def rpc_get_seamless(client: rpc.RpcClient) -> dict[str, Any]:
    return json.loads(client.invoke_get_string(RPC_METHOD_GET_SEAMLESS))


def rpc_get_stats_map(client: rpc.RpcClient) -> dict[str, str]:
    raw = client.invoke_get_string(RPC_METHOD_GET_STATS)
    out: dict[str, str] = {}
    for tok in raw.strip().split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def wait_resize_plan_ready(
    client: rpc.RpcClient,
    action: int,
    width: int,
    height: int,
    *,
    timeout: float = 30.0,
) -> dict[str, Any]:
    state = rpc_display_resize(client, action, 0, width, height)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and state.get("phase") == "planning":
        time.sleep(0.15)
        state = rpc_display_resize(client, 0, 0, 0, 0)
    if state.get("phase") not in ("ready", "unchanged"):
        raise RuntimeError(f"resize plan did not reach ready/unchanged: {state}")
    return state


def accept_resize_to(
    client: rpc.RpcClient,
    action: int,
    width: int,
    height: int,
    *,
    expect_refused: bool = False,
    timeout: float = 45.0,
) -> dict[str, Any]:
    plan = wait_resize_plan_ready(client, action, width, height, timeout=timeout)
    seq = int(plan["sequence"])
    if plan.get("phase") == "unchanged":
        if expect_refused:
            raise RuntimeError(f"expected refusal on {width}x{height}, got unchanged: {plan}")
        return {"plan": plan, "terminal": plan}
    state = rpc_display_resize(client, 2, seq, width if action == 4 else 0, height if action == 4 else 0)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if state.get("phase") in ("complete", "unchanged", "refused", "cancelled"):
            break
        time.sleep(0.2)
        state = rpc_display_resize(client, 0, 0, 0, 0)
    if expect_refused:
        if state.get("phase") != "refused":
            raise RuntimeError(f"expected phase='refused' for {width}x{height}, got: {state}")
    else:
        if state.get("phase") not in ("complete", "unchanged") or int(state.get("error", -1)) != 0:
            raise RuntimeError(f"resize confirm to {width}x{height} failed: {state}")
    return {"plan": plan, "terminal": state}


def launch_probe_interactive(
    guest: GuestSession,
    driver: UiDriver,
    *,
    open_testout: bool = True,
    expect_oneshot_exit: bool = False,
) -> dict[str, Any]:
    if open_testout:
        finder.open_path(
            driver, ("TestOut",), focus_desktop=True, timeout=30,
            settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
        )
    for attempt in range(2):
        log_offset = len(guest.log_text())
        driver.key("esc")
        time.sleep(0.3)
        driver.type_text("ModeQualProbe", delay=0.07)
        time.sleep(0.6)
        driver.key("super-o")

        if expect_oneshot_exit:
            deadline = time.monotonic() + (15.0 if attempt == 0 else 25.0)
            seen = False
            while time.monotonic() < deadline:
                guest.verify(require_live=True)
                if "[APP] frontApp='ModeQualProbe'" in guest.log_text()[log_offset:]:
                    seen = True
                    break
                time.sleep(0.2)
            if seen:
                snap = driver.wait_for(
                    finder.is_finder_owner,
                    timeout=35.0,
                    step="ModeQualProbe oneshot exited to Finder",
                )
                return {"log_offset": log_offset, "snapshot": snap}
        else:
            ev = wait_for_mq_title(guest, log_offset, kind="Ready", timeout=20.0)
            if ev is not None:
                return ev
        if attempt == 0:
            finder.open_path(
                driver, ("TestOut",), focus_desktop=True, timeout=30,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
    raise RuntimeError("ModeQualProbe did not reach foreground Ready state from TestOut")


def wait_for_mq_title(
    guest: GuestSession,
    since_offset: int,
    *,
    kind: str | None = None,
    min_step: int | None = None,
    expect_size: tuple[int, int, int] | None = None,
    timeout: float = 25.0,
) -> dict[str, Any] | None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        guest.verify(require_live=True)
        text = guest.log_text()
        slice_text = text[since_offset:]
        matches = list(MQ_TITLE_RE.finditer(slice_text))
        for m in reversed(matches):
            ev_kind = m.group(2)
            step = int(m.group(3))
            w, h, d = int(m.group(4)), int(m.group(5)), int(m.group(6))
            if ev_kind == "Fail":
                raise RuntimeError(f"ModeQualProbe reported failure title: {m.group(1)!r}")
            if kind is not None and ev_kind != kind:
                continue
            if min_step is not None and step < min_step:
                continue
            if expect_size is not None and (w, h, d) != expect_size:
                continue
            return {
                "title": m.group(1),
                "kind": ev_kind,
                "step": step,
                "width": w,
                "height": h,
                "depth": d,
                "ticks": int(m.group(7)),
                "next_offset": since_offset + m.end(),
            }
        time.sleep(0.2)
    return None


def send_mq_key_and_wait(
    guest: GuestSession,
    driver: UiDriver,
    key_char: str,
    *,
    kind: str,
    prev_step: int,
    expect_size: tuple[int, int, int] | None = None,
    timeout: float = 25.0,
) -> dict[str, Any]:
    offset = len(guest.log_text())
    driver.key(key_char)
    ev = wait_for_mq_title(
        guest,
        offset,
        kind=kind,
        min_step=prev_step + 1,
        expect_size=expect_size,
        timeout=timeout,
    )
    if ev is None:
        raise RuntimeError(
            f"timed out waiting for ModeQualProbe key={key_char!r} -> kind={kind!r} "
            f"step>={prev_step + 1} expect_size={expect_size}"
        )
    return ev


def capture_and_verify_pattern_png(
    driver: UiDriver,
    png_path: Path,
    expect_w: int,
    expect_h: int,
    *,
    gamma_half: bool = False,
) -> dict[str, Any]:
    """Capture a fresh non-incremental VNC PNG and verify dimensions + 4-quadrant RGB."""
    png_path.parent.mkdir(parents=True, exist_ok=True)
    deadline = time.monotonic() + 12.0
    last_size = (0, 0)
    while time.monotonic() < deadline:
        driver.vnc._client.captureScreen(str(png_path), incremental=False)
        with Image.open(png_path) as img:
            rgb = img.convert("RGB")
            last_size = rgb.size
            if rgb.size == (expect_w, expect_h):
                win_w = expect_w - 32
                win_h = expect_h - 88
                # Sample each quadrant interior inside window origin (16, 44)
                pts = {
                    "tl_red": (16 + win_w // 4, 44 + win_h // 4),
                    "tr_green": (16 + (win_w * 3) // 4, 44 + win_h // 4),
                    "bl_blue": (16 + win_w // 4, 44 + (win_h * 3) // 4),
                    "br_yellow": (16 + (win_w * 3) // 4, 44 + (win_h * 3) // 4),
                }
                samples = {name: rgb.getpixel(pt) for name, pt in pts.items()}
                r_tl, g_tl, b_tl = samples["tl_red"]
                r_tr, g_tr, b_tr = samples["tr_green"]
                r_bl, g_bl, b_bl = samples["bl_blue"]
                r_br, g_br, b_br = samples["br_yellow"]
                if gamma_half:
                    ok = (
                        105 <= r_tl <= 145 and g_tl <= 15 and b_tl <= 15
                        and r_tr <= 15 and 105 <= g_tr <= 145 and b_tr <= 15
                        and r_bl <= 15 and g_bl <= 15 and 105 <= b_bl <= 145
                        and 105 <= r_br <= 145 and 105 <= g_br <= 145 and b_br <= 15
                    )
                else:
                    ok = (
                        r_tl >= 230 and g_tl <= 25 and b_tl <= 25
                        and r_tr <= 25 and g_tr >= 230 and b_tr <= 25
                        and r_bl <= 25 and g_bl <= 25 and b_bl >= 230
                        and r_br >= 230 and g_br >= 230 and b_br <= 25
                    )
                if ok:
                    return {
                        "png": str(png_path),
                        "size": [expect_w, expect_h],
                        "gamma_half": gamma_half,
                        "samples": {k: list(v) for k, v in samples.items()},
                    }
        time.sleep(0.35)
    raise RuntimeError(
        f"VNC PNG verification failed for {png_path.name}: expected {expect_w}x{expect_h} "
        f"(gamma_half={gamma_half}), last_size={last_size}"
    )


def verify_cursor_and_four_corner_hits(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    mode_w: int,
    mode_h: int,
    depth: int,
    step: int,
) -> dict[str, Any]:
    """Converge authentic pointer on all 4 corners, check cursor_point, and verify hits."""
    driver.vnc.set_guest_geometry(mode_w, mode_h)
    # Content rect sits at (16, 44) with size (mode_w - 32, mode_h - 88); inset = 28.
    corners = [
        (16 + 28, 44 + 28),
        (mode_w - 16 - 28, 44 + 28),
        (16 + 28, mode_h - 44 - 28),
        (mode_w - 16 - 28, mode_h - 44 - 28),
    ]
    offset = len(guest.log_text())
    cursor_witnesses: list[dict[str, Any]] = []

    for idx, (tx, ty) in enumerate(corners):
        converge_deadline = time.monotonic() + 7.0
        got_pt: tuple[int, int] | None = None
        while time.monotonic() < converge_deadline:
            driver.vnc.move(tx, ty, settle=0.18)
            got_pt = rpc_client.cursor_point()
            if got_pt is not None and abs(got_pt[0] - tx) <= 8 and abs(got_pt[1] - ty) <= 8:
                break
            time.sleep(0.12)
        if got_pt is None or abs(got_pt[0] - tx) > 14 or abs(got_pt[1] - ty) > 14:
            raise RuntimeError(
                f"cursor alignment failed at {mode_w}x{mode_h} corner#{idx} "
                f"target=({tx},{ty}) cursor_point={got_pt}"
            )
        driver.vnc.click(tx, ty, settle=0.15)
        time.sleep(0.15)
        cursor_witnesses.append({
            "corner": idx,
            "target": [tx, ty],
            "cursor_point": [got_pt[0], got_pt[1]],
            "delta": [got_pt[0] - tx, got_pt[1] - ty],
        })

    hit_ev = wait_for_mq_title(
        guest,
        offset,
        kind="Hits",
        min_step=step,
        expect_size=(mode_w, mode_h, depth),
        timeout=15.0,
    )
    if hit_ev is None:
        # Retry any missed click once after convergence settle.
        for tx, ty in corners:
            driver.vnc.move(tx, ty, settle=0.25)
            driver.vnc.click(tx, ty, settle=0.2)
        hit_ev = wait_for_mq_title(
            guest,
            offset,
            kind="Hits",
            min_step=step,
            expect_size=(mode_w, mode_h, depth),
            timeout=15.0,
        )
    if hit_ev is None:
        raise RuntimeError(
            f"ModeQualProbe did not confirm all 4 corner hit targets at "
            f"{mode_w}x{mode_h}x{depth} step={step}"
        )
    stats = rpc_get_stats_map(rpc_client)
    return {
        "title": hit_ev["title"],
        "corners": cursor_witnesses,
        "hw_cursor_stats": {
            k: stats[k]
            for k in ("hwc_set_ok", "hwc_draw", "hwc_visible", "cursor_x", "cursor_y")
            if k in stats
        },
    }


def quit_probe_to_finder(guest: GuestSession, driver: UiDriver) -> Any:
    driver.key("q")
    return driver.wait_for(
        finder.is_finder_owner,
        timeout=30.0,
        step="ModeQualProbe exited to Finder on 'q'",
    )


def wait_for_dynamic_guest_size(
    rpc_client: rpc.RpcClient,
    want_w: int,
    want_h: int,
    *,
    timeout: float = 25.0,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout
    last_state: dict[str, Any] = {}
    while time.monotonic() < deadline:
        last_state = rpc_display_resize(rpc_client, 0, 0, 0, 0)
        aw = int(last_state.get("appliedWidth") or last_state.get("currentWidth") or 0)
        ah = int(last_state.get("appliedHeight") or last_state.get("currentHeight") or 0)
        if (aw, ah) == (want_w, want_h):
            return last_state
        time.sleep(0.3)
    raise RuntimeError(
        f"dynamic mode did not converge to {want_w}x{want_h} within {timeout}s: {last_state}"
    )


def validate_probe_journal(journal: str) -> dict[str, Any]:
    for line in journal.splitlines():
        if line.startswith("FAIL "):
            raise RuntimeError(f"ModeQualProbe journal recorded failure line: {line}\n{journal}")
    if "SUMMARY probe=pass " not in journal and "PASS PREP_DISABLE_ATI " not in journal:
        raise RuntimeError(f"ModeQualProbe journal missing pass summary:\n{journal}")
    samples = []
    for m in MODE_SAMPLE_RE.finditer(journal):
        samples.append({
            "step": int(m.group(1)),
            "reason": m.group(2),
            "width": int(m.group(3)),
            "height": int(m.group(4)),
            "depth": int(m.group(5)),
            "mode_id": m.group(6).lower(),
            "depth_mode": m.group(7).lower(),
            "stride": int(m.group(8)),
            "base_addr": m.group(9).lower(),
            "bounds": [int(x) for x in m.group(10).split(",")],
            "targets": [
                [int(m.group(11)), int(m.group(12))],
                [int(m.group(13)), int(m.group(14))],
                [int(m.group(15)), int(m.group(16))],
                [int(m.group(17)), int(m.group(18))],
            ],
        })
    return {
        "line_count": len(journal.splitlines()),
        "mode_samples": samples,
        "hit_lines": sum(1 for ln in journal.splitlines() if ln.startswith("PASS HIT_TARGET ")),
        "has_palette_8bit": "PASS PALETTE_8BIT " in journal,
        "has_gamma_half": "PASS GAMMA_HALF " in journal,
        "has_gamma_linear": "PASS GAMMA_LINEAR " in journal,
    }


def validate_boot_health(
    boot_log: Path,
    outcome: dict[str, Any],
    snapshot: Any,
    *,
    guest_vm: str,
    expect_sheepstation: bool,
    restart_split_offset: int | None = None,
) -> dict[str, Any]:
    log = boot_log.read_text(encoding="utf-8", errors="replace")
    if restart_split_offset is not None:
        dserr_gen1 = failure_bundle.analyze_dserr(log[:restart_split_offset])
        dserr_gen2 = failure_bundle.analyze_dserr(log[restart_split_offset:], snapshot=snapshot)
        if dserr_gen1.status != "clean" or dserr_gen2.status != "clean":
            raise RuntimeError(
                f"DSErrCode [$AF0] not clean across restart: "
                f"gen1={dserr_gen1.to_dict()} gen2={dserr_gen2.to_dict()}"
            )
        dserr_dict = {"status": "clean", "gen1": dserr_gen1.to_dict(), "gen2": dserr_gen2.to_dict()}
    else:
        dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
        if dserr.status != "clean":
            raise RuntimeError(f"DSErrCode [$AF0] not clean: {dserr.to_dict()}")
        dserr_dict = dserr.to_dict()

    fp_receipt = fast_path.receipts(log, runner="w2-mode-qual")
    ss_fp = run_ss_fastpath_tool(boot_log)
    if ss_fp["returncode"] != 0 or "LIVE" not in ss_fp["stdout"]:
        raise RuntimeError(f"ss-fastpath.py did not report LIVE: {ss_fp}")

    if (
        not observe.saw_clean_shutdown(log)
        or not outcome.get("powerdown")
        or outcome.get("exit_code") != 0
        or observe.saw_guest_crash(log)
    ):
        raise RuntimeError(f"guest shutdown or health failed: outcome={outcome}")
    if not ARCH_V0228_RE.search(log):
        raise RuntimeError("missing [ARCHITECTURE] architecture=coherent rom=v02.28")
    if not SYSV_0922_RE.search(log):
        raise RuntimeError("missing [SYSV] osVersion=0x0922")
    if not STANDARD_SCANOUT_RE.search(log):
        raise RuntimeError("missing [M11-FB] BAR0 scanout mapping receipt")

    sheepstation_lines = [
        ln for ln in log.splitlines() if ln.startswith("[SHEEPSTATION-")
    ]
    if expect_sheepstation:
        if not SHEEPSTATION_OF_RE.search(log):
            raise RuntimeError("missing [SHEEPSTATION-DISPLAY] OF node model=SheepStation,Display")
    else:
        if sheepstation_lines:
            raise RuntimeError(
                f"Standard Display control emitted unexpected [SHEEPSTATION-*] lines: {sheepstation_lines}"
            )

    log_for_vsl = log[restart_split_offset:] if restart_split_offset is not None else log
    vm = vm_policy.read(log)
    if guest_vm == "on" and (vm.policy != vm_policy.GUEST_CONTROLLED or not vm.vm_started):
        raise RuntimeError(f"expected guest VM on, got: {vm.to_dict()}")
    if guest_vm == "off" and (vm.policy != vm_policy.HYBRID or vm.state != vm_policy.HYBRID or vm.vm_started):
        raise RuntimeError(f"expected guest VM off (hybrid), got: {vm.to_dict()}")

    vsl_matches = list(NDRV_VSL_RE.finditer(log_for_vsl))
    if not vsl_matches:
        raise RuntimeError("missing [VIDEO-NDRV] guest service stats receipt")
    vsl_last = vsl_matches[-1]
    vsl_stats = {
        "installed": int(vsl_last.group(1)),
        "guest_vsl_do_calls": int(vsl_last.group(2)),
        "guest_vsl_do_errors": int(vsl_last.group(3)),
        "guest_vsl_do_last": int(vsl_last.group(4)),
    }
    if vsl_stats["installed"] != 1 or vsl_stats["guest_vsl_do_calls"] <= 0 or vsl_stats["guest_vsl_do_errors"] != 0:
        raise RuntimeError(f"VBL interrupt service degraded: {vsl_stats}")

    return {
        "dserr": dserr_dict,
        "fastpath_receipts": fp_receipt,
        "ss_fastpath": ss_fp,
        "vm_state": vm.to_dict(),
        "vsl_stats": vsl_stats,
        "sheepstation_log_count": len(sheepstation_lines),
    }


def run_prepare_no_ati_base(
    source_fixture: Path,
    probe_bin: Path,
    prep_dir: Path,
    prepared_disk_out: Path,
) -> dict[str, Any]:
    prep_dir.mkdir(parents=True, exist_ok=True)
    exchange = build_mode_testout_disk(prep_dir, probe_bin, init_mode="prepare_disable_ati")
    env = {
        **STANDARD_DISPLAY_ENV,
        "NS_SDL_HIDE_WINDOW": "1",
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }
    start_floor = int(time.time()) - 2
    with GuestSession(
        source_fixture,
        prep_dir / "ui",
        profile=PROFILE,
        clone_dest=prepared_disk_out,
        extra_env=env,
        native=native_nvram.launch_inputs("on"),
        admission_mode="shared",
        foreground_qualified=True,
        console_transport="vnc",
        timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        if os.path.samefile(source_fixture, prepared_disk_out):
            raise FatalHarnessError("FATAL-HARNESS: prepared_disk_out aliases source_fixture")
        exact_lease = verify_live_exact_lease(
            Path(guest.lease_identity.rundir_text), start_floor,
        )
        binary_path = Path(guest.lease_identity.binary)
        binary_sha256 = file_sha256(binary_path)
        binary_build_id = compute_binary_build_id(
            binary_path, Path(guest.lease_identity.rundir_text) / "launch",
        )
        try:
            if not wait_for_desktop(guest.guard, 120):
                raise RuntimeError("Finder [READY] not reached during ATI-disable prep")
            driver = UiDriver(
                session=guest,
                vnc=guest.attach_vnc(),
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=prep_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            res = launch_probe_interactive(
                guest, driver, open_testout=True, expect_oneshot_exit=True,
            )
            outcome = guest.shutdown(timeout=90)
        finally:
            guest.runner.copy_artifacts(prep_dir)

    journal = read_testout_file(exchange, prep_dir, "journal_mq.txt")
    (prep_dir / "journal_mq.txt").write_text(journal, encoding="utf-8")
    exchange.unlink(missing_ok=True)
    validate_probe_journal(journal)
    health = validate_boot_health(
        prep_dir / "boot.log",
        outcome,
        res["snapshot"],
        guest_vm="on",
        expect_sheepstation=False,
    )
    receipt = {
        "leg": "prep_disable_ati",
        "verdict": "PASS",
        "exact_lease": exact_lease,
        "binary_build_id": binary_build_id,
        "binary_sha256": binary_sha256,
        "prepared_disk": str(prepared_disk_out),
        "prepared_disk_sha256": file_sha256(prepared_disk_out),
        "journal": journal.strip(),
        "health": health,
    }
    (prep_dir / "result.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    return receipt


def _execute_single_boot(
    *,
    leg_name: str,
    base_disk: Path,
    source_fixture: Path,
    probe_bin: Path,
    leg_dir: Path,
    guest_vm: str,
    screen_arg: str,
    init_mode: str,
    hide_window: bool = True,
    sheepstation_display: bool = True,
    extra_leg_env: dict[str, str] | None = None,
    persistent_clone_path: Path | None = None,
    persistent_nvram: Any | None = None,
    max_vm_off_retries: int = 2,
    workload_fn: Any,
) -> dict[str, Any]:
    leg_dir.mkdir(parents=True, exist_ok=True)
    max_attempts = (1 + max_vm_off_retries) if guest_vm == "off" else 1

    for attempt in range(1, max_attempts + 1):
        shutil.rmtree(leg_dir / "ui", ignore_errors=True)
        exchange = build_mode_testout_disk(leg_dir / f"ex-a{attempt}", probe_bin, init_mode=init_mode)
        env: dict[str, str] = {
            **STANDARD_DISPLAY_ENV,
            "NS_SHEEPSTATION_DISPLAY": "1" if sheepstation_display else "0",
            "NS_VIDEO_MODE_LIST": "full",
            "NS_DYNAMIC_RESIZE": "1",
            "NS_UI_AUTH": "1",
            "NS_M18_GUEST_VM_OFF": "0" if guest_vm == "on" else "1",
            "NS_M18_DISK_CLASSIC": "1",
            "NS_M18_DISK_CLASSIC_DELAY": "2",
            "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
        }
        if sheepstation_display:
            env["NS_SHEEPSTATION_DISPLAY_ACCEL"] = "off"
        if hide_window:
            env["NS_SDL_HIDE_WINDOW"] = "1"
        if extra_leg_env:
            env.update(extra_leg_env)

        start_floor = int(time.time()) - 2
        attempt_stalled: PreReadyAaudStallError | None = None
        nvram_inputs = persistent_nvram if persistent_nvram is not None else native_nvram.launch_inputs("on")

        with tempfile.TemporaryDirectory(prefix=f"w2-mq-{leg_name}-a{attempt}-") as tmp_dir:
            if persistent_clone_path is not None:
                clone_dest: Path | None = None
                boot_media = persistent_clone_path
            else:
                clone_dest = Path(tmp_dir) / "system.dsk"
                boot_media = base_disk

            with GuestSession(
                boot_media,
                leg_dir / "ui",
                profile=PROFILE,
                clone_dest=clone_dest,
                extra_env=env,
                native=nvram_inputs,
                admission_mode="shared",
                foreground_qualified=True,
                console_transport="vnc",
                timeout=360,
                emulator_args=("--ether", "slirp", "--screen", screen_arg),
            ) as guest:
                active_disk = clone_dest if clone_dest is not None else boot_media
                if os.path.samefile(active_disk, source_fixture):
                    raise FatalHarnessError("FATAL-HARNESS: active disk aliases canonical source_fixture")
                if clone_dest is not None and os.path.samefile(clone_dest, base_disk):
                    raise FatalHarnessError("FATAL-HARNESS: clone_dest aliases prepared base_disk")

                exact_lease = verify_live_exact_lease(
                    Path(guest.lease_identity.rundir_text), start_floor,
                )
                binary_path = Path(guest.lease_identity.binary)
                binary_sha256 = file_sha256(binary_path)
                binary_build_id = compute_binary_build_id(
                    binary_path, Path(guest.lease_identity.rundir_text) / "launch",
                )
                workload_details: dict[str, Any] = {}
                snapshot: Any = None
                outcome: dict[str, Any] = {}
                try:
                    if not wait_for_desktop_or_aaud_stall(
                        guest.guard,
                        130,
                        detect_aaud_stall=(guest_vm == "off"),
                    ):
                        raise RuntimeError(f"Finder [READY] not reached on leg={leg_name}")
                    driver = UiDriver(
                        session=guest,
                        vnc=guest.attach_vnc(),
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=leg_dir,
                        guard_pipeline=guards.GuardPipeline(
                            [guards.DSErrGuard(), guards.DiskRepairGuard()]
                        ),
                    )
                    rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
                    if rpc_endpoint is None:
                        raise RuntimeError("C2.0 RPC endpoint missing from boot.log")
                    with rpc.RpcClient.connect(rpc_endpoint, timeout=5.0) as rpc_client:
                        rpc_client._stream.settimeout(15.0)
                        workload_details, snapshot = workload_fn(
                            guest, driver, rpc_client, leg_dir, exact_lease,
                        )
                    outcome = guest.shutdown(timeout=90)
                except PreReadyAaudStallError as exc:
                    attempt_stalled = exc
                finally:
                    guest.runner.copy_artifacts(leg_dir)
                    if not outcome.get("powerdown"):
                        lease_file = Path(exact_lease["rundir"]).parents[1] / "lease"
                        if lease_file.is_file():
                            lkv = newworld.key_value_file(lease_file)
                            if lkv.get("rundir") == exact_lease["rundir"]:
                                for k in ("emu_pid", "wrapper_pid"):
                                    raw_pid = lkv.get(k, "")
                                    if raw_pid.isdigit():
                                        try:
                                            os.kill(int(raw_pid), signal.SIGTERM)
                                        except OSError:
                                            pass
                                time.sleep(0.8)
                                subprocess.run([str(TOOLS / "ss-reap.sh")], capture_output=True)

        if attempt_stalled is not None:
            exchange.unlink(missing_ok=True)
            if attempt < max_attempts:
                print(
                    f"[RETRY] {leg_name} attempt {attempt}/{max_attempts}: {attempt_stalled}",
                    flush=True,
                )
                continue
            raise RuntimeError(f"{leg_name} exhausted VM-off 'aaud' retries: {attempt_stalled}")

        journal = read_testout_file(exchange, leg_dir, "journal_mq.txt")
        (leg_dir / "journal_mq.txt").write_text(journal, encoding="utf-8")
        exchange.unlink(missing_ok=True)
        shutil.rmtree(leg_dir / f"ex-a{attempt}", ignore_errors=True)

        journal_summary = validate_probe_journal(journal)
        health = validate_boot_health(
            leg_dir / "boot.log",
            outcome,
            snapshot,
            guest_vm=guest_vm,
            expect_sheepstation=sheepstation_display,
            restart_split_offset=workload_details.get("restart_gen2_offset"),
        )
        # Re-check exact lease token in copied lease record (require_live=False post-powerdown).
        post_pid, post_token = exact_lease_identity(
            Path(exact_lease["rundir"]), require_live=False,
        ) if Path(exact_lease["rundir"]).exists() else (exact_lease["emu_pid"], exact_lease["start_token"])
        if post_pid != exact_lease["emu_pid"] or post_token != exact_lease["start_token"]:
            raise FatalHarnessError("FATAL-HARNESS: lease identity drifted across run")

        result = {
            "leg": leg_name,
            "verdict": "PASS",
            "guest_vm": guest_vm,
            "profile": PROFILE,
            "screen_arg": screen_arg,
            "sheepstation_display": sheepstation_display,
            "boot_attempts": attempt,
            "exact_lease": exact_lease,
            "binary_build_id": binary_build_id,
            "binary_sha256": binary_sha256,
            "workload": workload_details,
            "journal_summary": journal_summary,
            "health": health,
        }
        (leg_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        return result

    raise RuntimeError(f"unreachable exit in _execute_single_boot({leg_name})")


# --- Individual Matrix Leg Workloads ---

def _workload_core(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    del exact_lease
    details: dict[str, Any] = {"modes_verified": {}, "depths_verified": {}, "transactions": {}}
    png_dir = leg_dir / "png"

    # 1. Record boot mode (restored from guest Display Preferences if present),
    #    then switch to 640x480x32 and verify PixMap/BAR0, VNC PNG, cursor & 4-corner hit targets.
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]
    details["initial_boot_mode"] = f"{ev['width']}x{ev['height']}x{ev['depth']}"
    if (ev["width"], ev["height"], ev["depth"]) != (640, 480, 32):
        accept_resize_to(rpc_client, 4, 640, 480)
        ev = send_mq_key_and_wait(
            guest, driver, "r", kind="Ready", prev_step=step, expect_size=(640, 480, 32),
        )
        step = ev["step"]
    st0 = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    gen_prev = int(st0["modeGeneration"])
    if gen_prev < 1 or int(st0.get("appliedRowBytes") or st0.get("stride") or 0) != 2560:
        raise RuntimeError(f"unexpected initial 640x480x32 RPC resize state: {st0}")
    png_640 = capture_and_verify_pattern_png(driver, png_dir / "640x480_32.png", 640, 480)
    hits_640 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 640, 480, 32, step)
    details["modes_verified"]["640x480x32"] = {
        "rpc_state": st0,
        "png": png_640,
        "hits": hits_640,
    }

    # 2. RPC Cancel (action=1 preview 800x600 -> action=3 cancel).
    plan_cancel = wait_resize_plan_ready(rpc_client, 1, 800, 600)
    cancelled = rpc_display_resize(rpc_client, 3, int(plan_cancel["sequence"]), 0, 0)
    if cancelled.get("phase") != "cancelled":
        raise RuntimeError(f"expected phase='cancelled', got {cancelled}")
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(640, 480, 32))
    step = ev["step"]
    details["transactions"]["cancel"] = {"plan_seq": plan_cancel["sequence"], "cancelled": cancelled}

    # 3. Timeout expiry + superseded ticket + unoffered manual size refusal (-5).
    plan_timeout = wait_resize_plan_ready(rpc_client, 1, 800, 600)
    seq_timeout = int(plan_timeout["sequence"])
    # Approval timer expires -> client sends cancel(seq_timeout); late confirm must NOT switch!
    expired_cancel = rpc_display_resize(rpc_client, 3, seq_timeout, 0, 0)
    late_confirm = rpc_display_resize(rpc_client, 2, seq_timeout, 0, 0)
    if late_confirm.get("phase") != "cancelled":
        raise RuntimeError(f"late confirm after timeout/cancel changed state: {late_confirm}")

    plan_t1 = wait_resize_plan_ready(rpc_client, 1, 800, 600)
    plan_t2 = wait_resize_plan_ready(rpc_client, 4, 1024, 768)
    stale_seq_try = rpc_display_resize(rpc_client, 2, int(plan_t1["sequence"]), 0, 0)
    if stale_seq_try.get("sequence") != plan_t2["sequence"] or stale_seq_try.get("phase") != "ready":
        raise RuntimeError(f"superseded ticket confirm mutated active T2: {stale_seq_try}")
    unoffered_try = rpc_display_resize(rpc_client, 2, int(plan_t2["sequence"]), 999, 777)
    if unoffered_try.get("phase") != "refused" or int(unoffered_try.get("error", 0)) != -5:
        raise RuntimeError(f"expected unoffered manual choice error=-5, got: {unoffered_try}")
    details["transactions"]["timeout_and_unoffered"] = {
        "expired_cancel_phase": expired_cancel.get("phase"),
        "late_confirm_phase": late_confirm.get("phase"),
        "superseded_ignored": True,
        "unoffered_error": unoffered_try.get("error"),
    }

    # 4. RPC Accept (nearest-fit action=1) -> 800x600x32 (id=0x83, stride=3200).
    sw_800 = accept_resize_to(rpc_client, 1, 800, 600)
    st_800 = sw_800["terminal"]
    if int(st_800["modeGeneration"]) <= gen_prev or int(st_800["appliedRowBytes"]) != 3200:
        raise RuntimeError(f"800x600 switch missing generation bump or stride=3200: {st_800}")
    gen_prev = int(st_800["modeGeneration"])
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(800, 600, 32))
    step = ev["step"]
    png_800 = capture_and_verify_pattern_png(driver, png_dir / "800x600_32.png", 800, 600)
    hits_800 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 800, 600, 32, step)
    details["modes_verified"]["800x600x32"] = {
        "switch": st_800,
        "png": png_800,
        "hits": hits_800,
    }

    # 5. RPC Accept (explicit action=4) -> 1024x768x32 (id=0x85, stride=4096).
    sw_1024 = accept_resize_to(rpc_client, 4, 1024, 768)
    st_1024 = sw_1024["terminal"]
    if int(st_1024["modeGeneration"]) <= gen_prev or int(st_1024["appliedRowBytes"]) != 4096:
        raise RuntimeError(f"1024x768 switch missing generation bump or stride=4096: {st_1024}")
    gen_prev = int(st_1024["modeGeneration"])
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    png_1024 = capture_and_verify_pattern_png(driver, png_dir / "1024x768_32.png", 1024, 768)
    hits_1024 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1024, 768, 32, step)
    details["modes_verified"]["1024x768x32"] = {
        "switch": st_1024,
        "png": png_1024,
        "hits": hits_1024,
    }

    # 6. Stale guest-state revalidation refusal (error=-4) + Depths 8/16/32-bit + Palette + Gamma!
    plan_stale = wait_resize_plan_ready(rpc_client, 1, 1280, 800)
    seq_stale = int(plan_stale["sequence"])
    # Mutate guest depth 32 -> 8 in-band via ModeQualProbe ('8' also runs 8-bit CLUT palette test!).
    ev = send_mq_key_and_wait(guest, driver, "8", kind="Ready", prev_step=step, expect_size=(1024, 768, 8))
    step = ev["step"]
    st_8bit = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if (
        int(st_8bit["appliedBits"]) != 8
        or int(st_8bit["appliedRowBytes"]) != 1024
        or int(st_8bit["modeGeneration"]) <= gen_prev
    ):
        raise RuntimeError(f"8-bit switch did not record stride=1024 & generation bump: {st_8bit}")
    gen_prev = int(st_8bit["modeGeneration"])
    png_8bit = capture_and_verify_pattern_png(driver, png_dir / "1024x768_8.png", 1024, 768)
    details["depths_verified"]["1024x768x8"] = {"rpc_state": st_8bit, "png": png_8bit}

    # Confirming plan_stale (planned at 32-bit, now guest is 8-bit) must refuse with error=-4!
    stale_confirm = rpc_display_resize(rpc_client, 2, seq_stale, 0, 0)
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline and stale_confirm.get("phase") not in ("refused", "complete", "cancelled"):
        time.sleep(0.15)
        stale_confirm = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if stale_confirm.get("phase") != "refused" or int(stale_confirm.get("error", 0)) != -4:
        raise RuntimeError(f"expected stale guest-state refusal error=-4, got: {stale_confirm}")
    details["transactions"]["stale_guest_revalidation"] = stale_confirm

    # Switch to 16-bit ('6') and verify stride=2048, generation bump, and VNC PNG.
    ev = send_mq_key_and_wait(guest, driver, "6", kind="Ready", prev_step=step, expect_size=(1024, 768, 16))
    step = ev["step"]
    st_16bit = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if (
        int(st_16bit["appliedBits"]) != 16
        or int(st_16bit["appliedRowBytes"]) != 2048
        or int(st_16bit["modeGeneration"]) <= gen_prev
    ):
        raise RuntimeError(f"16-bit switch did not record stride=2048 & generation bump: {st_16bit}")
    gen_prev = int(st_16bit["modeGeneration"])
    png_16bit = capture_and_verify_pattern_png(driver, png_dir / "1024x768_16.png", 1024, 768)
    details["depths_verified"]["1024x768x16"] = {"rpc_state": st_16bit, "png": png_16bit}

    # Switch back to 32-bit ('2') and verify stride=4096 + Gamma halved ('g') & linear ('l')!
    ev = send_mq_key_and_wait(guest, driver, "2", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    st_32bit = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if (
        int(st_32bit["appliedBits"]) != 32
        or int(st_32bit["appliedRowBytes"]) != 4096
        or int(st_32bit["modeGeneration"]) <= gen_prev
    ):
        raise RuntimeError(f"32-bit restore did not record stride=4096 & generation bump: {st_32bit}")
    gen_prev = int(st_32bit["modeGeneration"])
    details["depths_verified"]["1024x768x32_restored"] = {"rpc_state": st_32bit}

    ev = send_mq_key_and_wait(guest, driver, "g", kind="GammaHalf", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    # In 32-bit direct mode, SDL3 applies s_gamma_lut on texture/IOSurface upload
    # without mutating guest BAR0 or host_surface; verify VNC host_surface remains
    # uncorrupted RGB primaries while ModeQualProbe verifies cscGetGamma v128=64/v255=127.
    png_gamma_half = capture_and_verify_pattern_png(
        driver, png_dir / "1024x768_gamma_half.png", 1024, 768, gamma_half=False,
    )
    ev = send_mq_key_and_wait(guest, driver, "l", kind="GammaLin", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    png_gamma_lin = capture_and_verify_pattern_png(
        driver, png_dir / "1024x768_gamma_linear.png", 1024, 768, gamma_half=False,
    )
    details["gamma_verified"] = {"half_png": png_gamma_half, "linear_png": png_gamma_lin}

    # 7. RPC Accept -> Widescreen 1280x800x32 (id=0x8b, stride=5120) + corner (1236, 728) hit targets!
    sw_1280 = accept_resize_to(rpc_client, 4, 1280, 800)
    st_1280 = sw_1280["terminal"]
    if int(st_1280["modeGeneration"]) <= gen_prev or int(st_1280["appliedRowBytes"]) != 5120:
        raise RuntimeError(f"1280x800 switch missing generation bump or stride=5120: {st_1280}")
    gen_prev = int(st_1280["modeGeneration"])
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1280, 800, 32))
    step = ev["step"]
    png_1280 = capture_and_verify_pattern_png(driver, png_dir / "1280x800_32.png", 1280, 800)
    hits_1280 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1280, 800, 32, step)
    details["modes_verified"]["1280x800x32"] = {
        "switch": st_1280,
        "png": png_1280,
        "hits": hits_1280,
    }

    # 8. Follow Window (RPC_METHOD_DISPLAY_SIZE) + Rapid Resize burst across 300-tick cooldown!
    rpc_display_size(rpc_client, 800, 600)
    fw_state = wait_for_dynamic_guest_size(rpc_client, 800, 600, timeout=25.0)
    if int(fw_state["modeGeneration"]) <= gen_prev:
        raise RuntimeError(f"Follow Window switch did not increment modeGeneration: {fw_state}")
    gen_prev = int(fw_state["modeGeneration"])
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(800, 600, 32))
    step = ev["step"]

    burst_targets = [(1024, 768), (1280, 800), (640, 480), (1440, 900), (1024, 768)]
    for bw, bh in burst_targets:
        rpc_display_size(rpc_client, bw, bh)
        time.sleep(0.06)
    rapid_state = wait_for_dynamic_guest_size(rpc_client, 1024, 768, timeout=30.0)
    # Pause 1.5s to verify no trailing burst target overrides the final 1024x768 convergence.
    time.sleep(1.5)
    rapid_check = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if (rapid_check.get("appliedWidth"), rapid_check.get("appliedHeight")) != (1024, 768):
        raise RuntimeError(f"rapid resize burst drifted after settling at 1024x768: {rapid_check}")
    if int(rapid_check["modeGeneration"]) <= gen_prev:
        raise RuntimeError(f"rapid resize burst did not advance modeGeneration: {rapid_check}")
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    png_rapid = capture_and_verify_pattern_png(
        driver, png_dir / "1024x768_rapid_settled.png", 1024, 768,
    )
    hits_rapid = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1024, 768, 32, step)
    details["follow_window_and_rapid_resize"] = {
        "follow_window_800x600": fw_state,
        "burst_sequence": [f"{w}x{h}" for w, h in burst_targets],
        "settled_state": rapid_check,
        "settled_png": png_rapid,
        "settled_hits": hits_rapid,
    }

    snap = quit_probe_to_finder(guest, driver)
    return details, snap


def _workload_custom(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    del exact_lease
    png_dir = leg_dir / "png"
    # Booted with --screen win/960/600 and NS_VIDEO_MODE_LIST=default (non-catalogue APPLE_CUSTOM = 0x92, stride=3840).
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]
    boot_geometry = f"{ev['width']}x{ev['height']}x{ev['depth']}"
    if (ev["width"], ev["height"], ev["depth"]) != (960, 600, 32):
        accept_resize_to(rpc_client, 4, 960, 600)
        ev = send_mq_key_and_wait(
            guest, driver, "r", kind="Ready", prev_step=step, expect_size=(960, 600, 32),
        )
        step = ev["step"]
    st_init = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if int(st_init.get("appliedMode", 0)) != 0x92 or int(st_init.get("appliedRowBytes", 0)) != 3840:
        raise RuntimeError(f"expected APPLE_CUSTOM 0x92 stride=3840, got {st_init}")
    png_960 = capture_and_verify_pattern_png(driver, png_dir / "960x600_32_init.png", 960, 600)
    hits_960 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 960, 600, 32, step)

    # Switch away to catalogue 640x480x32 (0x81) and back to custom 960x600x32 (0x92).
    sw_640 = accept_resize_to(rpc_client, 4, 640, 480)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(640, 480, 32))
    step = ev["step"]

    sw_back = accept_resize_to(rpc_client, 4, 960, 600)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(960, 600, 32))
    step = ev["step"]
    png_back = capture_and_verify_pattern_png(driver, png_dir / "960x600_32_return.png", 960, 600)
    hits_back = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 960, 600, 32, step)

    snap = quit_probe_to_finder(guest, driver)
    return {
        "boot_geometry": boot_geometry,
        "custom_960x600_init": {"rpc_state": st_init, "png": png_960, "hits": hits_960},
        "switch_to_640x480": sw_640["terminal"],
        "switch_back_960x600": {"terminal": sw_back["terminal"], "png": png_back, "hits": hits_back},
    }, snap


def _workload_reopen_once(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    png_dir = leg_dir / "png"
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]

    # First switch 800x600 -> 1024x768 succeeds (establishing prior_mode = 1024x768x32).
    sw_1024 = accept_resize_to(rpc_client, 4, 1024, 768)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]

    # Second switch -> 1280x800 triggers NS_VIDEO_REOPEN_FAIL_TEST=1280x800:once!
    # Must NOT exit; must roll back to prior 1024x768x32 and refuse ticket with -17.
    failed_sw = accept_resize_to(rpc_client, 4, 1280, 800, expect_refused=True)
    term = failed_sw["terminal"]
    os.kill(exact_lease["emu_pid"], 0)  # Prove same PID did not exit()!
    if (
        not term.get("reopenFailed")
        or not term.get("reopenRecovered")
        or int(term.get("error", 0)) != -17
        or (term.get("appliedWidth"), term.get("appliedHeight"), term.get("appliedRowBytes")) != (1024, 768, 4096)
    ):
        raise RuntimeError(f"unexpected reopen-fail recovery state: {term}")

    m_rec = REOPEN_RECOVERY_RE.search(guest.log_text())
    if m_rec is None or m_rec.group(1) != "1280x800" or m_rec.group(3) != "prior" or m_rec.group(4) != "1024x768":
        raise RuntimeError(f"missing/mismatched [VIDEO-REOPEN-RECOVERY] log witness: {m_rec}")

    # Prove desktop, BAR0, redraw thread, VBL, and pointer hit targets remain live at 1024x768x32!
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]
    png_recovered = capture_and_verify_pattern_png(driver, png_dir / "1024x768_after_reopen_fail.png", 1024, 768)
    hits_recovered = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1024, 768, 32, step)

    # Retry 1280x800 now that :once was consumed -> must succeed cleanly!
    retry_1280 = accept_resize_to(rpc_client, 4, 1280, 800, expect_refused=False)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1280, 800, 32))
    step = ev["step"]
    png_retry = capture_and_verify_pattern_png(driver, png_dir / "1280x800_after_retry.png", 1280, 800)
    hits_retry = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1280, 800, 32, step)

    snap = quit_probe_to_finder(guest, driver)
    return {
        "prior_1024x768": sw_1024["terminal"],
        "injected_reopen_failure": term,
        "recovery_log": m_rec.group(0),
        "recovered_png": png_recovered,
        "recovered_hits": hits_recovered,
        "retry_1280x800_succeeded": retry_1280["terminal"],
        "retry_png": png_retry,
        "retry_hits": hits_retry,
    }, snap


def _workload_reopen_double_fallback(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    png_dir = leg_dir / "png"
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]

    # Switch 800x600 -> 1024x768 first so prior_mode is 1024x768 (not 640x480).
    accept_resize_to(rpc_client, 4, 1024, 768)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(1024, 768, 32))
    step = ev["step"]

    # NS_VIDEO_REOPEN_FAIL_TEST=1440x900:twice fails 1440x900 AND prior 1024x768 ->
    # driver recovers to safe_fallback 640x480 and returns controlErr (-17) to DM;
    # Mac OS 9 Display Manager observes cscGetCurMode == 640x480, re-issues
    # cscSwitchMode(1024x768) (which now succeeds as remaining==0), and returns -17.
    failed_sw = accept_resize_to(rpc_client, 4, 1440, 900, expect_refused=True)
    term = failed_sw["terminal"]
    os.kill(exact_lease["emu_pid"], 0)
    if int(term.get("error", 0)) != -17:
        raise RuntimeError(f"expected controlErr (-17) on double reopen failure, got: {term}")

    m_rec = REOPEN_RECOVERY_RE.search(guest.log_text())
    if m_rec is None or m_rec.group(1) != "1440x900" or m_rec.group(3) != "safe_fallback" or m_rec.group(4) != "640x480":
        raise RuntimeError(f"expected recovered=safe_fallback active=640x480 in boot.log, got: {m_rec}")

    active_w = int(term.get("appliedWidth") or 1024)
    active_h = int(term.get("appliedHeight") or 768)
    ev = send_mq_key_and_wait(
        guest, driver, "r", kind="Ready", prev_step=step, expect_size=(active_w, active_h, 32),
    )
    step = ev["step"]
    png_fb = capture_and_verify_pattern_png(
        driver, png_dir / f"{active_w}x{active_h}_post_safe_fallback.png", active_w, active_h,
    )
    hits_fb = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, active_w, active_h, 32, step)

    snap = quit_probe_to_finder(guest, driver)
    return {
        "double_fail_terminal": term,
        "recovery_log": m_rec.group(0),
        "fallback_png": png_fb,
        "fallback_hits": hits_fb,
    }, snap


def _workload_next_boot_verify(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    del exact_lease
    png_dir = leg_dir / "png"
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]
    w, h, d = ev["width"], ev["height"], ev["depth"]
    st = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    png_boot = capture_and_verify_pattern_png(driver, png_dir / f"nextboot_{w}x{h}_{d}.png", w, h)
    hits_boot = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, w, h, d, step)
    snap = quit_probe_to_finder(guest, driver)
    return {
        "boot_mode": f"{w}x{h}x{d}",
        "rpc_state": st,
        "png": png_boot,
        "hits": hits_boot,
    }, snap


def _workload_fullscreen_seamless(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    del exact_lease
    png_dir = leg_dir / "png"
    ev = launch_probe_interactive(guest, driver, open_testout=True)
    step = ev["step"]
    if (ev["width"], ev["height"], ev["depth"]) != (800, 600, 32):
        accept_resize_to(rpc_client, 4, 800, 600)
        ev = send_mq_key_and_wait(
            guest, driver, "r", kind="Ready", prev_step=step, expect_size=(800, 600, 32),
        )
        step = ev["step"]

    # 1. Seamless round-trip (false -> true -> false).
    s_before = rpc_get_seamless(rpc_client)
    s_on = rpc_set_seamless(rpc_client, 1)
    s_mid = rpc_get_seamless(rpc_client)
    if not s_on.get("ok") or not s_on.get("seamless") or not s_mid.get("seamless"):
        raise RuntimeError(f"Seamless enable failed: on={s_on} mid={s_mid}")
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(800, 600, 32))
    step = ev["step"]
    s_off = rpc_set_seamless(rpc_client, 0)
    s_after = rpc_get_seamless(rpc_client)
    if not s_off.get("ok") or s_off.get("seamless") or s_after.get("seamless"):
        raise RuntimeError(f"Seamless disable failed: off={s_off} after={s_after}")

    # 2. Fullscreen round-trip (windowed -> fullscreen -> windowed).
    wf_before = rpc_client.get_window_frame()
    rpc_client.set_fullscreen(True)
    deadline = time.monotonic() + 10.0
    wf_fs = rpc_client.get_window_frame()
    while time.monotonic() < deadline and not wf_fs.get("fullscreen"):
        time.sleep(0.25)
        wf_fs = rpc_client.get_window_frame()
    if not wf_fs.get("fullscreen"):
        raise RuntimeError(f"SDL window did not enter fullscreen: {wf_fs}")
    # Give Cocoa Spaces + optional dynamic fullscreen sync 1.5s, then exit fullscreen.
    time.sleep(1.5)
    st_during_fs = rpc_display_resize(rpc_client, 0, 0, 0, 0)

    rpc_client.set_fullscreen(False)
    deadline = time.monotonic() + 10.0
    wf_restored = rpc_client.get_window_frame()
    while time.monotonic() < deadline and wf_restored.get("fullscreen"):
        time.sleep(0.25)
        wf_restored = rpc_client.get_window_frame()
    if wf_restored.get("fullscreen"):
        raise RuntimeError(f"SDL window did not exit fullscreen: {wf_restored}")

    # Wait for NSDisplayFullscreenOnExit dynamic restore back to 800x600 (or ensure 800x600).
    st_post_fs = wait_for_dynamic_guest_size(rpc_client, 800, 600, timeout=25.0)
    ev = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step, expect_size=(800, 600, 32))
    step = ev["step"]
    png_post = capture_and_verify_pattern_png(driver, png_dir / "800x600_post_fs_seamless.png", 800, 600)
    hits_post = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 800, 600, 32, step)

    snap = quit_probe_to_finder(guest, driver)
    return {
        "seamless": {
            "before": s_before,
            "enabled": s_on,
            "disabled": s_off,
            "after": s_after,
        },
        "fullscreen": {
            "frame_before": wf_before,
            "frame_fullscreen": wf_fs,
            "resize_state_during_fs": st_during_fs,
            "frame_restored": wf_restored,
            "resize_state_restored": st_post_fs,
        },
        "post_roundtrip_png": png_post,
        "post_roundtrip_hits": hits_post,
    }, snap


def _workload_finder_restart(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    png_dir = leg_dir / "png"
    # Gen-1: boot 800x600 -> switch 1024x768 -> verify ModeQualProbe + hit targets -> quit to Finder.
    ev1 = launch_probe_interactive(guest, driver, open_testout=True)
    step1 = ev1["step"]
    sw_gen1 = accept_resize_to(rpc_client, 4, 1024, 768)
    gen1_mode_gen = int(sw_gen1["terminal"]["modeGeneration"])
    ev1 = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step1, expect_size=(1024, 768, 32))
    step1 = ev1["step"]
    png_gen1 = capture_and_verify_pattern_png(driver, png_dir / "1024x768_gen1_pre_restart.png", 1024, 768)
    hits_gen1 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1024, 768, 32, step1)
    quit_probe_to_finder(guest, driver)

    # Trigger authentic Finder Special -> Restart on the SAME emulator PID.
    gen0_offset = guest._epoch_offset

    def _restart_began() -> bool:
        return _has_reset_ack(guest.log_text()[gen0_offset:])

    restart_deadline = time.monotonic() + 75.0
    while time.monotonic() < restart_deadline and not _restart_began():
        snap_finder = driver.wait_for(
            finder.is_finder_owner,
            timeout=15.0,
            step="Finder foreground ready for Special -> Restart",
        )
        uidump.sync_guest_geometry(driver.vnc, snap_finder)
        try:
            menus.select_menu(
                driver, "Special", "Restart", snapshot=snap_finder, allow_shortcut=False,
            )
        except Exception:
            if _restart_began():
                break
        wait_until = time.monotonic() + 10.0
        while time.monotonic() < wait_until and not _restart_began():
            time.sleep(0.25)
    if not _restart_began():
        raise RuntimeError("Finder Special -> Restart did not trigger Cuda RESET within 75s")
    epoch = guest.await_same_pid_restart(unwind_timeout=45.0, ready_timeout=240.0)
    if epoch.emu_pid != exact_lease["emu_pid"]:
        raise FatalHarnessError(
            f"FATAL-HARNESS: Finder Restart changed PID {exact_lease['emu_pid']} -> {epoch.emu_pid}"
        )

    # Gen-2: verify monotonic modeGeneration > gen1_mode_gen, relaunch ModeQualProbe, and switch to 1280x800!
    st_gen2_boot = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    if int(st_gen2_boot["modeGeneration"]) <= gen1_mode_gen:
        raise RuntimeError(
            f"modeGeneration did not advance across same-PID Restart: "
            f"gen1={gen1_mode_gen} gen2_boot={st_gen2_boot}"
        )
    ev2 = launch_probe_interactive(guest, driver, open_testout=True)
    step2 = ev2["step"]
    sw_gen2 = accept_resize_to(rpc_client, 4, 1280, 800)
    ev2 = send_mq_key_and_wait(guest, driver, "r", kind="Ready", prev_step=step2, expect_size=(1280, 800, 32))
    step2 = ev2["step"]
    png_gen2 = capture_and_verify_pattern_png(driver, png_dir / "1280x800_gen2_post_restart.png", 1280, 800)
    hits_gen2 = verify_cursor_and_four_corner_hits(guest, driver, rpc_client, 1280, 800, 32, step2)
    snap2 = quit_probe_to_finder(guest, driver)

    return {
        "restart_gen2_offset": epoch.end_offset,
        "same_pid": epoch.emu_pid,
        "gen1_switch_1024x768": sw_gen1["terminal"],
        "gen1_png": png_gen1,
        "gen1_hits": hits_gen1,
        "gen2_boot_state": st_gen2_boot,
        "gen2_switch_1280x800": sw_gen2["terminal"],
        "gen2_png": png_gen2,
        "gen2_hits": hits_gen2,
    }, snap2


def _workload_standard_control(
    guest: GuestSession,
    driver: UiDriver,
    rpc_client: rpc.RpcClient,
    leg_dir: Path,
    exact_lease: dict[str, Any],
) -> tuple[dict[str, Any], Any]:
    del leg_dir, exact_lease
    st = rpc_display_resize(rpc_client, 0, 0, 0, 0)
    res = launch_probe_interactive(
        guest, driver, open_testout=True, expect_oneshot_exit=True,
    )
    return {"rpc_state": st}, res["snapshot"]


def run_single_leg_dispatch(
    leg_name: str,
    base_disk: Path,
    source_fixture: Path,
    probe_bin: Path,
    leg_dir: Path,
    max_vm_off_retries: int,
) -> dict[str, Any]:
    if leg_name == "core_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/640/480",
            init_mode="sheepstation",
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_core,
        )
    if leg_name == "core_vm_off":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="off",
            screen_arg="win/640/480",
            init_mode="sheepstation",
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_core,
        )
    if leg_name == "custom_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/960/600",
            init_mode="sheepstation",
            extra_leg_env={"NS_VIDEO_MODE_LIST": "default"},
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_custom,
        )
    if leg_name == "custom_vm_off":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="off",
            screen_arg="win/960/600",
            init_mode="sheepstation",
            extra_leg_env={"NS_VIDEO_MODE_LIST": "default"},
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_custom,
        )
    if leg_name == "reopen_once_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            extra_leg_env={"NS_VIDEO_REOPEN_FAIL_TEST": "1280x800:once"},
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_reopen_once,
        )
    if leg_name == "reopen_once_vm_off":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="off",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            extra_leg_env={"NS_VIDEO_REOPEN_FAIL_TEST": "1280x800:once"},
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_reopen_once,
        )
    if leg_name == "reopen_fallback_boot1":
        clone_path = leg_dir.parent / "persistent_reopen_clone.dsk"
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            extra_leg_env={"NS_VIDEO_REOPEN_FAIL_TEST": "1440x900:twice"},
            persistent_clone_path=clone_path,
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_reopen_double_fallback,
        )
    if leg_name == "reopen_fallback_boot2":
        clone_path = leg_dir.parent / "persistent_reopen_clone.dsk"
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            persistent_clone_path=clone_path,
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_next_boot_verify,
        )
    if leg_name == "fullscreen_seamless_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            hide_window=False,
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_fullscreen_seamless,
        )
    if leg_name == "finder_restart_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="sheepstation",
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_finder_restart,
        )
    if leg_name == "standard_control_vm_on":
        return _execute_single_boot(
            leg_name=leg_name,
            base_disk=base_disk,
            source_fixture=source_fixture,
            probe_bin=probe_bin,
            leg_dir=leg_dir,
            guest_vm="on",
            screen_arg="win/800/600",
            init_mode="standard_oneshot",
            sheepstation_display=False,
            max_vm_off_retries=max_vm_off_retries,
            workload_fn=_workload_standard_control,
        )
    raise ValueError(f"unknown single leg {leg_name!r}")


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--source-fixture", type=Path, default=None)
    ap.add_argument("--probe", type=Path, default=DEFAULT_PROBE)
    ap.add_argument("--artifacts-dir", type=Path, default=DEFAULT_ARTIFACTS)
    ap.add_argument("--legs", default="all", help="Comma-separated legs or 'all'")
    ap.add_argument("--max-vm-off-aaud-retries", type=int, default=2)
    ap.add_argument("--prepare-only-out", type=Path, default=None)
    ap.add_argument("--prepared-base", type=Path, default=None,
                    help="Reuse an existing prepared no-ATI private base clone")
    ap.add_argument("--skip-passed", action="store_true",
                    help="Reuse existing PASS result.json receipts in artifacts-dir")
    ap.add_argument("--single-leg", default=None)
    return ap.parse_args()


def main() -> int:
    args = parse_args()
    system_resolved = args.system.resolve()
    source_fixture = (args.source_fixture or system_resolved).resolve()
    probe_resolved = args.probe.resolve()
    artifacts_root = args.artifacts_dir.resolve()

    if not system_resolved.is_file():
        raise FileNotFoundError(f"missing system disk {system_resolved}")
    if not probe_resolved.is_file():
        raise FileNotFoundError(f"missing ModeQualProbe binary {probe_resolved}")

    if args.prepare_only_out is not None:
        if not native_nvram.wrapped():
            wrap_root = (artifacts_root / "nvram_bundle").resolve()
            shutil.rmtree(wrap_root, ignore_errors=True)
            return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), wrap_root)
        run_prepare_no_ati_base(
            source_fixture, probe_resolved, artifacts_root, args.prepare_only_out.resolve(),
        )
        return 0

    if args.single_leg is not None:
        if not native_nvram.wrapped():
            if args.single_leg == "reopen_fallback_boot1":
                wrap_root = (artifacts_root.parent / "shared_nvram").resolve()
                shutil.rmtree(wrap_root, ignore_errors=True)
                return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), wrap_root)
            if args.single_leg == "reopen_fallback_boot2":
                creator = native_nvram.creator_path()
                bundle = (artifacts_root.parent / "shared_nvram" / "vm.sheepvm").resolve()
                id_file = bundle / "nvram-state" / "identity.json"
                if not id_file.is_file():
                    raise RuntimeError(f"missing persisted NVRAM identity.json from boot1: {id_file}")
                device_id = json.loads(id_file.read_text(encoding="utf-8"))["id"]
                cmd = [
                    str(creator), "--nvram-exec", "--bundle", str(bundle),
                    "--device", str(device_id), "--",
                    sys.executable, "-u", str(Path(__file__).resolve()), *sys.argv[1:],
                ]
                return subprocess.run(cmd).returncode
            wrap_root = (artifacts_root / "nvram_bundle").resolve()
            shutil.rmtree(wrap_root, ignore_errors=True)
            return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), wrap_root)
        run_single_leg_dispatch(
            args.single_leg,
            system_resolved,
            source_fixture,
            probe_resolved,
            artifacts_root,
            max(0, args.max_vm_off_aaud_retries),
        )
        return 0

    if args.legs.strip().lower() == "all":
        legs = list(ALL_LEGS)
    else:
        legs = [tok.strip() for tok in args.legs.split(",") if tok.strip()]
        unknown = [tok for tok in legs if tok not in ALL_LEGS]
        if unknown:
            raise ValueError(f"unknown legs {unknown}; valid={ALL_LEGS}")

    artifacts_root.mkdir(parents=True, exist_ok=True)
    fixture_stat_before = {
        "size": source_fixture.stat().st_size,
        "mtime_ns": source_fixture.stat().st_mtime_ns,
        "sha256": file_sha256(source_fixture),
    }

    summary_runs: list[dict[str, Any]] = []
    prep_receipt: dict[str, Any] | None = None

    with tempfile.TemporaryDirectory(prefix="w2-mode-qual-base-") as base_tmp:
        if args.prepared_base is not None and args.prepared_base.is_file():
            boot_base_disk = args.prepared_base.resolve()
            if os.path.samefile(boot_base_disk, source_fixture):
                raise FatalHarnessError("FATAL-HARNESS: --prepared-base aliases source_fixture")
            existing_prep = artifacts_root / "prep_disable_ati" / "result.json"
            if existing_prep.is_file():
                prep_receipt = json.loads(existing_prep.read_text(encoding="utf-8"))
        else:
            prep_dir = artifacts_root / "prep_disable_ati"
            boot_base_disk = Path(base_tmp) / "prepared-no-ati-base.dsk"
            print(f"=== Preparing private no-ATI base clone -> {prep_dir} ===", flush=True)
            prep_cmd = [
                sys.executable,
                str(Path(__file__).resolve()),
                "--system", str(source_fixture),
                "--probe", str(probe_resolved),
                "--artifacts-dir", str(prep_dir),
                "--prepare-only-out", str(boot_base_disk),
            ]
            rc = subprocess.run(prep_cmd, text=True).returncode
            if rc != 0:
                raise RuntimeError(f"prep_disable_ati failed with rc={rc}")
            prep_receipt = json.loads((prep_dir / "result.json").read_text(encoding="utf-8"))

        for leg in legs:
            if leg == "reopen_fallback_nextboot":
                pair_dir = artifacts_root / leg
                b1_res = pair_dir / "reopen_fallback_boot1" / "result.json"
                b2_res = pair_dir / "reopen_fallback_boot2" / "result.json"
                if args.skip_passed and b1_res.is_file() and b2_res.is_file():
                    r1 = json.loads(b1_res.read_text(encoding="utf-8"))
                    r2 = json.loads(b2_res.read_text(encoding="utf-8"))
                    if r1.get("verdict") == "PASS" and r2.get("verdict") == "PASS":
                        print(f"=== Reusing PASS receipts for {leg} ===", flush=True)
                        summary_runs.extend([r1, r2])
                        continue
                shutil.rmtree(pair_dir, ignore_errors=True)
                pair_dir.mkdir(parents=True, exist_ok=True)
                persistent_clone = pair_dir / "persistent_reopen_clone.dsk"
                shutil.copyfile(boot_base_disk, persistent_clone)
                try:
                    for sub_leg in ("reopen_fallback_boot1", "reopen_fallback_boot2"):
                        sub_dir = pair_dir / sub_leg
                        print(f"=== Running {leg}/{sub_leg} -> {sub_dir} ===", flush=True)
                        cmd = [
                            sys.executable,
                            str(Path(__file__).resolve()),
                            "--single-leg", sub_leg,
                            "--system", str(boot_base_disk),
                            "--source-fixture", str(source_fixture),
                            "--probe", str(probe_resolved),
                            "--max-vm-off-aaud-retries", str(max(0, args.max_vm_off_aaud_retries)),
                            "--artifacts-dir", str(sub_dir),
                        ]
                        rc = subprocess.run(cmd, text=True).returncode
                        if rc != 0:
                            raise RuntimeError(f"{leg}/{sub_leg} failed with rc={rc}")
                        res = json.loads((sub_dir / "result.json").read_text(encoding="utf-8"))
                        summary_runs.append(res)
                finally:
                    persistent_clone.unlink(missing_ok=True)
                    (pair_dir / "persistent_nvram.bin").unlink(missing_ok=True)
            else:
                leg_dir = artifacts_root / leg
                res_file = leg_dir / "result.json"
                if args.skip_passed and res_file.is_file():
                    existing = json.loads(res_file.read_text(encoding="utf-8"))
                    if existing.get("verdict") == "PASS":
                        print(f"=== Reusing PASS receipt for leg={leg} ===", flush=True)
                        summary_runs.append(existing)
                        continue
                shutil.rmtree(leg_dir, ignore_errors=True)
                print(f"=== Running leg={leg} -> {leg_dir} ===", flush=True)
                cmd = [
                    sys.executable,
                    str(Path(__file__).resolve()),
                    "--single-leg", leg,
                    "--system", str(boot_base_disk),
                    "--source-fixture", str(source_fixture),
                    "--probe", str(probe_resolved),
                    "--max-vm-off-aaud-retries", str(max(0, args.max_vm_off_aaud_retries)),
                    "--artifacts-dir", str(leg_dir),
                ]
                rc = subprocess.run(cmd, text=True).returncode
                if rc != 0:
                    raise RuntimeError(f"leg={leg} failed with rc={rc}")
                res = json.loads((leg_dir / "result.json").read_text(encoding="utf-8"))
                summary_runs.append(res)

    fixture_stat_after = {
        "size": source_fixture.stat().st_size,
        "mtime_ns": source_fixture.stat().st_mtime_ns,
        "sha256": file_sha256(source_fixture),
    }
    if fixture_stat_after != fixture_stat_before:
        raise FatalHarnessError(
            f"FATAL-HARNESS: canonical fixture changed! before={fixture_stat_before} after={fixture_stat_after}"
        )

    build_ids = sorted({r["binary_build_id"] for r in summary_runs})
    binary_shas = sorted({r["binary_sha256"] for r in summary_runs})
    if len(build_ids) != 1 or len(binary_shas) != 1:
        raise RuntimeError(
            f"mixed binary provenance across matrix runs: build_ids={build_ids} shas={binary_shas}"
        )

    matrix_summary = {
        "verdict": "PASS",
        "generated_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "artifacts_root": str(artifacts_root),
        "profile": PROFILE,
        "binary_build_id": build_ids[0],
        "binary_sha256": binary_shas[0],
        "source_fixture": str(source_fixture),
        "source_fixture_sha256": fixture_stat_after["sha256"],
        "fixture_unchanged": True,
        "prep_disable_ati": prep_receipt,
        "run_count": len(summary_runs),
        "runs": summary_runs,
    }
    out_json = artifacts_root / "matrix_summary.json"
    out_json.write_text(json.dumps(matrix_summary, indent=2) + "\n", encoding="utf-8")
    print(f"PHASE 2 MODE MATRIX PASS ({len(summary_runs)} scored boots) -> {out_json}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
