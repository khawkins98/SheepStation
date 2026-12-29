#!/usr/bin/env python3
"""Live Mac OS 9.2.2 v02.28 Native Gestures runner (#228 / #205).

Compares baseline host-sleep `RpcConsole` input (`held_drag` / `menu_select`)
against bounded guest-timed `RPC_METHOD_INPUT_GESTURE` on independent private
APFS clones of an installed Mac OS 9.2.2 disk under `newworld-native-product-v0228`
with `NS_RTC_EPOCH=3879103029`, zero AppleBridge, zero Guest Agent, and MCP off
for direct harness runs.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict
import json
import multiprocessing
import os
from pathlib import Path
import secrets
import statistics
import sys
import threading
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS, TOOLS / "core", TOOLS / "diagnostics"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

from run_ati_pixel_witness import build_testout_disk, read_testout_journal  # noqa: E402
from sse2e import (  # noqa: E402
    drive,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    guards,
    hilite,
    journey,
    native_nvram,
    session,
    shutdown_wait,
    uidump,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.rpc import RpcClient, RpcError, RpcTimeoutError, RpcUnavailableError, socket_path_from_log  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-import-source.dsk")
DEFAULT_PROBE = SHEEPSHAVER / "build" / "guest-gesture-probe" / "GuestGestureProbe.bin"
APP_NAME = "GuestGestureProbe"
JOURNAL_NAME = "gesture_probe.txt"
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"

# Canonical 5-point TrackTest stroke from #228.
CANONICAL_POINTS: tuple[tuple[int, int], ...] = (
    (150, 210),
    (225, 275),
    (300, 200),
    (375, 275),
    (450, 210),
)

# Distorted path starting at (150,210) and ending at exact (450,210) without
# hitting the middle corners: MUST produce a different pad SHA-256 and FAIL.
DISTORTED_POINTS: tuple[tuple[int, int], ...] = (
    (150, 210),
    (300, 210),
    (450, 210),
)

# Widget coordinates when GuestGestureProbe window is at (20, 44) (fits 640x480 & 800x600).
SCROLL_THUMB_START = (510, 62)
SCROLL_THUMB_END = (510, 260)
OBJ_START = (568, 94)
OBJ_END = (568, 194)
TITLEBAR_START = (200, 34)
TITLEBAR_END = (240, 64)
PING_POINT = (569, 329)


def _cpu_load_worker(stop_evt: Any) -> None:
    x = 1234567
    while not stop_evt.is_set():
        for _ in range(50000):
            x = (x * 1103515245 + 12345) & 0x7FFFFFFF


class HostLoadPool:
    """Bounded CPU load generator with guaranteed cleanup."""

    def __init__(self, workers: int | None = None) -> None:
        cpu_n = os.cpu_count() or 4
        self._workers = max(2, min(cpu_n, workers or cpu_n))
        self._stop: Any = None
        self._procs: list[multiprocessing.Process] = []

    def __enter__(self) -> "HostLoadPool":
        ctx = multiprocessing.get_context("fork")
        self._stop = ctx.Event()
        for _ in range(self._workers):
            p = ctx.Process(target=_cpu_load_worker, args=(self._stop,), daemon=True)
            p.start()
            self._procs.append(p)
        time.sleep(0.35)
        return self

    def __exit__(self, *_exc: Any) -> None:
        if self._stop is not None:
            self._stop.set()
        for p in self._procs:
            p.join(timeout=2.0)
            if p.is_alive():
                p.terminate()
                p.join(timeout=1.0)
        self._procs.clear()


def _parse_kv_line(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    parts = line.strip().split()
    if parts:
        out["_kind"] = parts[0]
    for tok in parts[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def parse_gesture_journal(text: str) -> dict[str, Any]:
    rows = [_parse_kv_line(ln) for ln in text.splitlines() if ln.strip()]
    by_kind: dict[str, list[dict[str, str]]] = {}
    for row in rows:
        by_kind.setdefault(row.get("_kind", ""), []).append(row)
    return {
        "init": by_kind.get("INIT", [None])[0],
        "layout": by_kind.get("LAYOUT", [None])[0],
        "ref": by_kind.get("REF", [None])[0],
        "strokes": by_kind.get("STROKE", []),
        "menus": by_kind.get("MENU", []),
        "scrolls": by_kind.get("SCROLL", []),
        "windrags": by_kind.get("WINDRAG", []),
        "objdrags": by_kind.get("OBJDRAG", []),
        "clicks": by_kind.get("CLICK", []),
        "stalls_armed": by_kind.get("STALL_ARMED", []),
        "stalls_begin": by_kind.get("STALL_BEGIN", []),
        "stalls_end": by_kind.get("STALL_END", []),
        "exit": by_kind.get("EXIT", [None])[-1],
    }


def _rpc_snapshot(console, *, ownership: str | None = None) -> uidump.Snapshot:
    nonce = secrets.token_hex(8)
    raw = console._rpc.ui_snapshot(nonce=nonce, ownership=ownership)
    snap = uidump.Snapshot(raw)
    if ownership == "foreground-v1":
        snap.foreground_process = uidump.validate_foreground(raw, nonce)
    return snap


def _make_driver(guest, console, artifacts: Path) -> UiDriver:
    return UiDriver(
        session=guest,
        console=console,
        snapshot_transport=guest.snapshot_transport,
        dump_dir=guest.dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
    )


def _launch_probe(guest, console, artifacts: Path) -> uidump.Snapshot:
    waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder ready",
        timeout=90,
        snapshot_timeout=15.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    driver = _make_driver(guest, console, artifacts)
    time.sleep(waits.DEFAULT_RESTORE_SETTLE_S)
    finder_ui.close_to_desktop(driver, timeout=90, step_timeout=35.0, snapshot_timeout=15.0)
    finder_ui.open_path(
        driver, ("TestOut",), close_to_desktop_first=False, focus_desktop=True,
        timeout=90, snapshot_timeout=15.0, settle_restore=None,
    )
    finder_ui.dispatch_open(driver, "GuestGesture", parent_title="TestOut", key_delay=0.07)

    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        try:
            snap = _rpc_snapshot(console, ownership="foreground-v1")
            front = snap.front_window()
            if front is not None and "gesture probe" in front.title.lower():
                time.sleep(0.4)
                return snap
        except (RpcError, RpcTimeoutError, RpcUnavailableError, ValueError, RuntimeError):
            pass
        time.sleep(0.3)
    raise RuntimeError("GuestGestureProbe window did not become foreground within 30s")


def _find_gesture_menu_coords(snap: uidump.Snapshot) -> tuple[int, int, int]:
    """Return (menu_x, item_x, item_y) for Gesture -> Action Beta (item 2)."""
    if snap.menu_bar:
        for menu in snap.menu_bar.menus:
            if menu.title.strip().lower() == "gesture":
                mx = int(menu.left + max(10, menu.width // 2))
                return mx, mx + 12, 46
    return 104, 116, 46


def _baseline_stroke(console, points: tuple[tuple[int, int], ...]) -> dict[str, Any]:
    """Current main host-sleep RpcConsole drag across waypoints."""
    t0 = time.monotonic()
    start_x, start_y = points[0]
    console.pointer_move(start_x, start_y)
    time.sleep(0.25)
    console._rpc.input_button(0, 1)
    release_t0 = 0.0
    try:
        time.sleep(0.12)
        for (ax, ay), (bx, by) in zip(points, points[1:]):
            console._drag_to(ax, ay, bx, by, step_delay=0.01)
            time.sleep(0.08)
        time.sleep(0.12)
    finally:
        release_t0 = time.monotonic()
        console._rpc.input_button(0, 0)
    release_rpc_ms = round((time.monotonic() - release_t0) * 1000.0, 2)
    time.sleep(0.18)
    return {
        "method": "baseline_host_sleep",
        "elapsed_ms": round((time.monotonic() - t0) * 1000.0, 2),
        "release_rpc_ms": release_rpc_ms,
        "end_cursor": list(console.cursor_point() or ()),
    }


def _native_stroke(
    console,
    points: tuple[tuple[int, int], ...],
    *,
    max_segment_px: int = 0,
    start_dwell_ticks: int = 3,
    waypoint_dwell_ticks: int = 1,
    end_dwell_ticks: int = 3,
    settle_ticks: int = 1,
    tolerance_px: int = 0,
) -> dict[str, Any]:
    steps = console.build_polyline_gesture_steps(
        points,
        button=0,
        start_dwell_ticks=start_dwell_ticks,
        waypoint_dwell_ticks=waypoint_dwell_ticks,
        end_dwell_ticks=end_dwell_ticks,
        max_segment_px=max_segment_px,
    )
    reply = console.input_gesture(
        steps,
        path="linear",
        tolerance_px=tolerance_px,
        settle_ticks=settle_ticks,
        stall_timeout_ms=2500,
        wall_timeout_ms=25000,
    )
    time.sleep(0.08)
    return reply


def _native_drag(console, start: tuple[int, int], end: tuple[int, int]) -> dict[str, Any]:
    steps = console.build_polyline_gesture_steps(
        (start, end),
        button=0,
        start_dwell_ticks=4,
        waypoint_dwell_ticks=0,
        end_dwell_ticks=4,
        max_segment_px=0,
    )
    reply = console.input_gesture(
        steps, path="linear", tolerance_px=0, settle_ticks=1, stall_timeout_ms=2500, wall_timeout_ms=15000,
    )
    time.sleep(0.15)
    return reply


def _native_menu_select(console, menu_x: int, item_x: int, item_y: int) -> dict[str, Any]:
    steps = [
        {"x": menu_x, "y": 10, "buttons": 1, "dwell_ticks": 6},
        {"x": item_x, "y": item_y, "buttons": 1, "dwell_ticks": 6},
        {"x": item_x, "y": item_y, "buttons": 0, "dwell_ticks": 0},
    ]
    reply = console.input_gesture(
        steps, path="linear", tolerance_px=0, settle_ticks=1, stall_timeout_ms=2500, wall_timeout_ms=15000,
    )
    time.sleep(0.15)
    return reply


def _summarize_strokes(
    items: list[dict[str, str]],
    reference_sha: str | None = None,
    canonical_ref_sha: str | None = None,
) -> dict[str, Any]:
    digests = [it.get("sha256", "") for it in items]
    unique_digests = sorted(set(digests))
    ref = reference_sha or (max(unique_digests, key=digests.count) if unique_digests else "")
    ordered3_pass = sum(1 for it in items if int(it.get("ordered3", "0")) == 5)
    ordered1_pass = sum(1 for it in items if int(it.get("ordered1", "0")) == 5)
    exact_corners = sum(
        1 for it in items
        if all(int(it.get(f"c{k}", "99")) == 0 for k in range(5))
    )
    bbox_exact = sum(1 for it in items if it.get("bbox", "") == "150,200,450,275")
    ticks = [int(it.get("ticks", "0")) for it in items]
    max_devs = [int(it.get("max_dev_d10", "0")) / 10.0 for it in items]
    symdiffs = [int(it["symdiff"]) for it in items if "symdiff" in it]
    out1s = [int(it["out1"]) for it in items if "out1" in it]
    out2s = [int(it["out2"]) for it in items if "out2" in it]
    ref_exact = sum(
        1 for it in items
        if (canonical_ref_sha and it.get("sha256") == canonical_ref_sha)
        or it.get("ref_match") == "1"
    )
    final_btn_up = sum(1 for it in items if int(it.get("final_btn", "1")) == 0)
    return {
        "count": len(items),
        "unique_sha256_count": len(unique_digests),
        "reference_sha256": ref,
        "reference_sha256_matches": digests.count(ref) if ref else 0,
        "canonical_ref_sha256": canonical_ref_sha or "",
        "canonical_ref_exact_matches": ref_exact,
        "exact_all5_corners": exact_corners,
        "bbox_exact_count": bbox_exact,
        "ordered3_all5": ordered3_pass,
        "ordered1_all5": ordered1_pass,
        "symdiff_min": min(symdiffs) if symdiffs else None,
        "symdiff_max": max(symdiffs) if symdiffs else None,
        "out1_min": min(out1s) if out1s else None,
        "out1_max": max(out1s) if out1s else None,
        "out2_min": min(out2s) if out2s else None,
        "out2_max": max(out2s) if out2s else None,
        "out2_zero_count": sum(1 for v in out2s if v == 0),
        "ticks_min": min(ticks) if ticks else None,
        "ticks_max": max(ticks) if ticks else None,
        "ticks_median": statistics.median(ticks) if ticks else None,
        "max_dev_px_min": min(max_devs) if max_devs else None,
        "max_dev_px_max": max(max_devs) if max_devs else None,
        "final_btn_up": final_btn_up,
    }


def _run_live_restart_isolation(guest, console) -> tuple[Any, dict[str, Any]]:
    """Trigger authentic Special -> Restart mid-gesture and verify cancellation + Gen-2 isolation."""
    sock_path = socket_path_from_log(guest.log_text())
    if sock_path is None:
        raise RuntimeError("could not resolve RPC socket path for restart isolation")
    snap_pre = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated,
        step="authenticated Finder before Restart isolation",
        timeout=60, snapshot_timeout=15.0, lease=guest.runner, alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    restart_y = hilite.special_item_y(snap_pre, ("Restart", "Restart "))

    # Arm a long gesture in the background, then immediately trigger authentic Restart!
    # We use direct mouse hover dwell in the bottom-left desktop corner so it doesn't interfere
    # with the Special menu click, then watch it cancel with reason="restart" on Gen-2 reset.
    before_log_len = len(guest.log_text())
    restart_holder: dict[str, Any] = {}
    slow_restart_plan = {
        "action": "run",
        "path": "direct",
        "steps": [
            {"x": 40, "y": 440, "buttons": 0, "dwell_ticks": 500},
            {"x": 80, "y": 440, "buttons": 0, "dwell_ticks": 500},
        ],
        "tolerance_px": 4,
        "settle_ticks": 0,
        "stall_timeout_ms": 5000,
        "wall_timeout_ms": 20000,
    }

    # First initiate authentic Restart via Special -> Restart, then launch the in-flight gesture
    # right as Cuda restart begins (or start gesture after menu release). Better: use SIGHUP?
    # No, authentic Special -> Restart: trigger Special -> Restart first, then immediately fire
    # a background gesture during shutdown/restart transition, AND verify it aborts with restart
    # or is rejected before Gen-2 boots cleanly with zero leaked clicks!
    console.menu_select(230, 270, restart_y)

    def _run_during_restart() -> None:
        try:
            with RpcClient.connect(sock_path, timeout=20.0) as peer_r:
                restart_holder["reply"] = peer_r.input_gesture(slow_restart_plan)
        except Exception as exc:
            restart_holder["error"] = f"{type(exc).__name__}: {exc}"

    t = threading.Thread(target=_run_during_restart, daemon=True)
    t.start()
    guest.await_same_pid_restart(ready_timeout=240.0)
    t.join(timeout=20.0)
    if t.is_alive():
        raise RuntimeError("gesture thread did not terminate across Restart")
    rep = restart_holder.get("reply")
    if not isinstance(rep, dict) or rep.get("status") != "cancelled" or rep.get("reason") != "restart":
        raise RuntimeError(f"gesture across Restart did not cancel with reason='restart': {restart_holder}")
    console_gen2 = guest.reconnect_console(timeout=30.0)
    snap_gen2 = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated,
        step="authenticated Finder after same-PID Restart",
        timeout=90, snapshot_timeout=15.0, lease=guest.runner, alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    caps_gen2 = console_gen2.input_gesture_capabilities()
    if int(caps_gen2.get("session_epoch", 0)) <= int(rep.get("session_epoch", 0)):
        raise RuntimeError(f"session_epoch did not advance across Restart: before={rep} after={caps_gen2}")
    return console_gen2, {
        "gesture_across_restart": rep,
        "gen2_session_epoch": caps_gen2.get("session_epoch"),
        "gen2_finder_authenticated": hilite.finder_authenticated(snap_gen2),
    }


def _shutdown_from_finder(guest, console) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated,
        step="authenticated Finder before Shut Down",
        timeout=60, snapshot_timeout=15.0, lease=runner, alive=runner.is_running,
        capture_bundle_on_failure=False,
    )
    y = hilite.special_item_y(snap, ("Shut Down", "Shut Down "))
    tail = shutdown_wait.LogTail(guest.boot_log)
    try:
        console.menu_select(230, 270, y)
    except session.LifecycleLeaseExited:
        pass
    progress = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(runner.proc),
        read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(60),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"guest Shut Down exited {exit_code}")
    final = runner.read_scored_boot_log()
    return final, {
        "exit_code": exit_code,
        "wait": progress.to_dict(),
        "slot_outcome": runner.slot_outcome(),
        "powerdown": POWERDOWN in final,
    }


def _await_return_to_finder(guest, console, timeout: float = 45.0) -> uidump.Snapshot:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            snap = _rpc_snapshot(console, ownership="foreground-v1")
            if hilite.finder_authenticated(snap):
                return snap
        except (RpcError, RpcTimeoutError, RpcUnavailableError, ValueError, RuntimeError):
            pass
        time.sleep(0.4)
    raise RuntimeError("did not return to authenticated Finder after probe quit")


def _run_live_negative_controls(guest, console) -> dict[str, Any]:
    """Exercise pre-press rejection, cancel, disconnect, app stall, OHCI stall."""
    sock_path = socket_path_from_log(guest.log_text())
    if sock_path is None:
        raise RuntimeError("could not resolve RPC socket path from boot.log")
    out: dict[str, Any] = {}

    # 1. Invalid & oversized plans MUST be rejected before pressing!
    bad_plans = [
        {"action": "run", "steps": []},
        {"action": "run", "steps": [{"x": 100, "y": 100, "buttons": 0}] * 129},
        {"action": "run", "steps": [{"x": -5, "y": 100, "buttons": 0}]},
        {"action": "run", "steps": [{"x": 999, "y": 100, "buttons": 0}]},
        {"action": "run", "steps": [{"x": 150, "y": 210, "buttons": 1}]},
        {"action": "run", "steps": [
            {"x": 150, "y": 210, "buttons": 1, "dwell_ticks": 600},
            {"x": 200, "y": 210, "buttons": 1, "dwell_ticks": 600},
            {"x": 250, "y": 210, "buttons": 1, "dwell_ticks": 600},
            {"x": 250, "y": 210, "buttons": 0, "dwell_ticks": 1},
        ]},
    ]
    rejected_reasons: list[str] = []
    for plan in bad_plans:
        rep = console._rpc.input_gesture(plan)
        if rep.get("ok") is not False or rep.get("status") != "rejected":
            raise RuntimeError(f"invalid plan was not rejected before pressing: {rep}")
        rejected_reasons.append(str(rep.get("reason", "")))
    out["pre_press_rejected"] = {"count": len(rejected_reasons), "reasons": rejected_reasons}

    # 2. Live cancellation mid-gesture via second control peer.
    cancel_holder: dict[str, Any] = {}
    slow_plan = {
        "action": "run",
        "steps": [
            {"x": 150, "y": 210, "buttons": 1, "dwell_ticks": 240},
            {"x": 450, "y": 210, "buttons": 0, "dwell_ticks": 0},
        ],
        "tolerance_px": 0,
        "settle_ticks": 1,
        "stall_timeout_ms": 2000,
        "wall_timeout_ms": 15000,
    }

    def _run_slow_for_cancel() -> None:
        with RpcClient.connect(sock_path, timeout=15.0) as peer2:
            cancel_holder["reply"] = peer2.input_gesture(slow_plan)

    t = threading.Thread(target=_run_slow_for_cancel, daemon=True)
    t.start()
    time.sleep(0.35)
    cancel_ack = console.cancel_input_gesture()
    t.join(timeout=10.0)
    if t.is_alive() or "reply" not in cancel_holder:
        raise RuntimeError("cancelled gesture worker did not exit cleanly")
    c_rep = cancel_holder["reply"]
    if c_rep.get("status") != "cancelled" or not c_rep.get("release_confirmed"):
        raise RuntimeError(f"live cancel failed: {c_rep}")
    out["live_cancel"] = {"ack": cancel_ack, "result": c_rep}
    time.sleep(0.15)

    # 3. Live disconnect mid-gesture -> immediate cancel + release!
    peer_disc = RpcClient.connect(sock_path, timeout=15.0)
    disc_err: list[str] = []

    def _run_slow_for_disconnect() -> None:
        try:
            peer_disc.input_gesture(slow_plan)
        except Exception as exc:
            disc_err.append(f"{type(exc).__name__}: {exc}")

    t_disc = threading.Thread(target=_run_slow_for_disconnect, daemon=True)
    t_disc.start()
    time.sleep(0.35)
    peer_disc.close()
    t_disc.join(timeout=5.0)
    # Wait briefly for emulator worker to detect EOF, release button, and clear busy flag.
    deadline = time.monotonic() + 5.0
    cleared = False
    while time.monotonic() < deadline:
        probe_rep = console.input_gesture(
            [{"x": 150, "y": 210, "buttons": 0, "dwell_ticks": 1}],
            tolerance_px=2,
            settle_ticks=0,
        )
        if probe_rep.get("status") == "completed":
            cleared = True
            out["live_disconnect"] = {
                "client_err": disc_err,
                "post_disconnect_probe": probe_rep,
            }
            break
        time.sleep(0.1)
    if not cleared:
        raise RuntimeError("disconnect did not cancel active gesture cleanly")

    # 4. Live app-level stalled-polling mode ('s' arms 180-tick non-polling spin on mouseDown).
    console.key("s")
    time.sleep(0.25)
    app_stall_rep = console.input_gesture(
        [
            {"x": 180, "y": 210, "buttons": 1, "dwell_ticks": 4},
            {"x": 260, "y": 210, "buttons": 1, "dwell_ticks": 4},
            {"x": 260, "y": 210, "buttons": 0, "dwell_ticks": 0},
        ],
        tolerance_px=0,
        settle_ticks=1,
        stall_timeout_ms=2000,
    )
    # Wait for guest app's 3s stall spin to conclude and flush STALL_END.
    time.sleep(3.6)
    out["app_stall_mode"] = app_stall_rep

    # 5. Live OHCI/guest-polling stall via VM sleep mid-gesture -> explicit unconfirmed_release!
    stall_holder: dict[str, Any] = {}
    stall_plan = {
        "action": "run",
        "steps": [
            {"x": 160, "y": 210, "buttons": 1, "dwell_ticks": 120},
            {"x": 300, "y": 210, "buttons": 0, "dwell_ticks": 0},
        ],
        "tolerance_px": 0,
        "settle_ticks": 1,
        "stall_timeout_ms": 250,
        "wall_timeout_ms": 5000,
    }

    def _run_for_ohci_stall() -> None:
        with RpcClient.connect(sock_path, timeout=15.0) as peer3:
            stall_holder["reply"] = peer3.input_gesture(stall_plan)

    t_stall = threading.Thread(target=_run_for_ohci_stall, daemon=True)
    t_stall.start()
    time.sleep(0.35)
    console._rpc.set_vm_sleep(True, "i228-stall-control")
    try:
        t_stall.join(timeout=6.0)
    finally:
        console._rpc.set_vm_sleep(False)
    time.sleep(0.3)
    if t_stall.is_alive() or "reply" not in stall_holder:
        raise RuntimeError("OHCI stall gesture worker did not return")
    s_rep = stall_holder["reply"]
    if (
        s_rep.get("ok") is not False
        or s_rep.get("status") != "stalled"
        or s_rep.get("release_confirmed") is not False
        or s_rep.get("unconfirmed_release") is not True
    ):
        raise RuntimeError(f"OHCI stall did not report explicit unconfirmed release: {s_rep}")
    out["ohci_stall_unconfirmed_release"] = s_rep

    return out


def run_suite(args: argparse.Namespace) -> int:
    root = args.artifact_dir.resolve()
    root.mkdir(mode=0o700, parents=True, exist_ok=False)
    source = args.system.resolve(strict=True)
    probe = args.probe.resolve(strict=True)

    result: dict[str, Any] = {
        "verdict": "UNMEASURED",
        "method": args.method,
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source": str(source),
        "probe": str(probe),
        "probe_sha256": session.file_sha256(probe),
        "repeats": args.repeats,
        "max_segment_px": args.max_segment_px,
    }

    try:
        with ExitStack() as stack:
            medium = session.clone_disk(source, root / "system.dsk").resolve()
            session.apply_su_schedule("off", source, medium, result)
            result["binary_sha256"] = session.file_sha256(session.EMULATOR)
            exchange = build_testout_disk(root, probe, app_name=APP_NAME)

            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"i228-{args.method}-{secrets.token_hex(6)}"
                return runner

            guest = session.GuestSession(
                medium,
                root / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_UI_AUTH": "1",
                    "NS_UI_PROCESS_CENSUS": "1",
                    "NS_UI_PROCESS_CENSUS_GUEST_FULL": "1",
                    "NS_INPUT_LOCKOUT": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
                },
                foreground_qualified=True,
                # Keep the native gesture trial free of extra input-path delays.
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=600,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            result["lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            result["provenance"] = provenance

            if not drive._await_ready(guest.runner, 480):
                raise RuntimeError("initial Finder READY missing")
            console = guest.attach_console()
            snap_probe = _launch_probe(guest, console, root)
            menu_x, item_x, item_y = _find_gesture_menu_coords(snap_probe)

            if args.method == "native":
                caps = console.input_gesture_capabilities()
                if not caps.get("ok") or not caps.get("capabilities", {}).get("supported"):
                    raise RuntimeError(f"native gesture capability not supported: {caps}")
                result["capabilities"] = caps

            idle_runs: list[dict[str, Any]] = []
            load_pre = list(os.getloadavg())
            for _ in range(args.repeats):
                if args.method == "baseline":
                    idle_runs.append(_baseline_stroke(console, CANONICAL_POINTS))
                else:
                    idle_runs.append(
                        _native_stroke(console, CANONICAL_POINTS, max_segment_px=args.max_segment_px)
                    )
            load_after_idle = list(os.getloadavg())

            loaded_runs: list[dict[str, Any]] = []
            with HostLoadPool():
                load_during = list(os.getloadavg())
                for _ in range(args.repeats):
                    if args.method == "baseline":
                        loaded_runs.append(_baseline_stroke(console, CANONICAL_POINTS))
                    else:
                        loaded_runs.append(
                            _native_stroke(console, CANONICAL_POINTS, max_segment_px=args.max_segment_px)
                        )
                load_after_loaded = list(os.getloadavg())

            # Distorted path control (starts at P0, ends at P4, skips P1..P3).
            if args.method == "baseline":
                distorted_obs = _baseline_stroke(console, DISTORTED_POINTS)
                console.menu_select(menu_x, item_x, item_y, settle=0.35)
                time.sleep(0.25)
                console.held_drag(*SCROLL_THUMB_START, *SCROLL_THUMB_END, settle=0.35, hold=0.25)
                time.sleep(0.25)
                console.held_drag(*OBJ_START, *OBJ_END, settle=0.35, hold=0.25)
                time.sleep(0.25)
                console.held_drag(*TITLEBAR_START, *TITLEBAR_END, settle=0.35, hold=0.25)
                time.sleep(0.25)
                widget_obs: dict[str, Any] = {"method": "baseline_host_sleep"}
            else:
                distorted_obs = _native_stroke(
                    console, DISTORTED_POINTS, max_segment_px=args.max_segment_px
                )
                menu_rep = _native_menu_select(console, menu_x, item_x, item_y)
                scroll_rep = _native_drag(console, SCROLL_THUMB_START, SCROLL_THUMB_END)
                obj_rep = _native_drag(console, OBJ_START, OBJ_END)
                win_rep = _native_drag(console, TITLEBAR_START, TITLEBAR_END)
                widget_obs = {
                    "menu": menu_rep,
                    "scroll": scroll_rep,
                    "objdrag": obj_rep,
                    "windrag": win_rep,
                }

            # Reset window geometry & verify ordinary manual pointer input works afterward.
            console.key("r")
            time.sleep(0.3)
            console.click_when_converged(*PING_POINT, settle=3.0, tolerance=4)
            time.sleep(0.25)

            neg_obs: dict[str, Any] = {}
            if args.method == "native" and args.with_negative_controls:
                neg_obs = _run_live_negative_controls(guest, console)
                # Verify manual pointer click STILL works cleanly after all negative controls!
                console.click_when_converged(*PING_POINT, settle=3.0, tolerance=4)
                time.sleep(0.25)

            # Quit probe cleanly.
            console.key("q")
            snap_done = _await_return_to_finder(guest, console, timeout=45.0)
            restart_obs: dict[str, Any] = {}
            if args.method == "native" and args.with_restart_isolation:
                console, restart_obs = _run_live_restart_isolation(guest, console)
                snap_done = _await_return_to_finder(guest, console, timeout=45.0)
            final_log, shutdown_info = _shutdown_from_finder(guest, console)
            dserr_v = failure_bundle.analyze_dserr(final_log, snapshot=snap_done)

            journal_text = read_testout_journal(exchange, root, journal_name=JOURNAL_NAME)
            (root / JOURNAL_NAME).write_text(journal_text, encoding="utf-8")
            parsed = parse_gesture_journal(journal_text)

            strokes = parsed["strokes"]
            idle_strokes = strokes[: args.repeats]
            loaded_strokes = strokes[args.repeats : 2 * args.repeats]
            distorted_stroke = strokes[2 * args.repeats] if len(strokes) > 2 * args.repeats else None

            canonical_ref_sha = (parsed["ref"] or {}).get("sha256", "")
            idle_sum = _summarize_strokes(idle_strokes, canonical_ref_sha=canonical_ref_sha)
            ref_sha = idle_sum["reference_sha256"]
            loaded_sum = _summarize_strokes(
                loaded_strokes, reference_sha=ref_sha, canonical_ref_sha=canonical_ref_sha
            )
            distorted_failed_ref = (
                distorted_stroke is not None
                and distorted_stroke.get("sha256") != ref_sha
                and (not canonical_ref_sha or distorted_stroke.get("sha256") != canonical_ref_sha)
                and int(distorted_stroke.get("ordered3", "5")) < 5
                and int(distorted_stroke.get("out2", "999")) > 100
                and int(distorted_stroke.get("end_x", "0")) == 450
                and int(distorted_stroke.get("end_y", "0")) == 210
            )

            guest.runner.copy_artifacts(root)
            result["bootLogReceipts"] = fast_path.receipts(
                final_log, runner=f"native-gestures-{args.method}-922", best_effort_warning=True,
            )
            result["loadavg"] = {
                "pre_idle": load_pre,
                "post_idle": load_after_idle,
                "during_loaded": load_during,
                "post_loaded": load_after_loaded,
            }
            result["journal"] = parsed
            result["summary"] = {
                "direct_pointer_ext": (parsed["init"] or {}).get("direct_pointer_ext"),
                "applebridge_ext": (parsed["init"] or {}).get("applebridge_ext"),
                "guest_agent_ext": (parsed["init"] or {}).get("guest_agent_ext"),
                "idle": idle_sum,
                "loaded": loaded_sum,
                "distorted": distorted_stroke,
                "distorted_rejected_as_expected": distorted_failed_ref,
                "menus": parsed["menus"],
                "scrolls": parsed["scrolls"],
                "objdrags": parsed["objdrags"],
                "windrags": parsed["windrags"],
                "clicks": parsed["clicks"],
                "stalls_begin": parsed["stalls_begin"],
                "stalls_end": parsed["stalls_end"],
            }
            result["host_timings"] = {
                "idle": idle_runs,
                "loaded": loaded_runs,
                "distorted": distorted_obs,
                "widgets": widget_obs,
            }
            if neg_obs:
                result["negative_controls"] = neg_obs
            if restart_obs:
                result["restart_isolation"] = restart_obs
            result["dserr"] = asdict(dserr_v)
            result["shutdown"] = shutdown_info

            base_ok = (
                dserr_v.status == "clean"
                and shutdown_info["powerdown"]
                and distorted_failed_ref
                and len(parsed["menus"]) >= 1
                and int(parsed["menus"][0].get("menu", "0")) == 130
                and int(parsed["menus"][0].get("item", "0")) == 2
                and len(parsed["scrolls"]) >= 1
                and int(parsed["scrolls"][0].get("part", "0")) == 129
                and int(parsed["scrolls"][0].get("after", "0")) > int(parsed["scrolls"][0].get("before", "0"))
                and len(parsed["objdrags"]) >= 1
                and int(parsed["objdrags"][0].get("after_y", "0")) > int(parsed["objdrags"][0].get("before_y", "0")) + 50
                and len(parsed["windrags"]) >= 1
                and int(parsed["windrags"][0].get("after_x", "0")) > int(parsed["windrags"][0].get("before_x", "0")) + 20
                and len(parsed["clicks"]) >= 1
            )
            if args.method == "native":
                native_ok = (
                    base_ok
                    and idle_sum["exact_all5_corners"] == args.repeats
                    and loaded_sum["exact_all5_corners"] == args.repeats
                    and idle_sum["ordered1_all5"] == args.repeats
                    and loaded_sum["ordered1_all5"] == args.repeats
                    and idle_sum["bbox_exact_count"] == args.repeats
                    and loaded_sum["bbox_exact_count"] == args.repeats
                    and idle_sum["out2_zero_count"] == args.repeats
                    and loaded_sum["out2_zero_count"] == args.repeats
                    and (idle_sum["max_dev_px_max"] or 99.0) <= 2.0
                    and (loaded_sum["max_dev_px_max"] or 99.0) <= 2.0
                    and idle_sum["final_btn_up"] == args.repeats
                    and loaded_sum["final_btn_up"] == args.repeats
                    and all(r.get("ok") and r.get("release_confirmed") and not r.get("direct_pointer_active") for r in idle_runs + loaded_runs)
                )
                result["verdict"] = "PASS" if native_ok else "FAIL"
            else:
                result["verdict"] = "PASS" if base_ok else "FAIL"
            (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
    except Exception as exc:
        result.update(verdict="FAIL", reason=f"{type(exc).__name__}: {exc}")
        (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
        print(f"NATIVE-GESTURES-922 ({args.method}): FAIL {exc} ({root})", flush=True)
        return 1
    finally:
        drive.reactor_shutdown()

    print(
        f"NATIVE-GESTURES-922 ({args.method}): {result['verdict']} "
        f"shutdown={result['shutdown']['wait']['outcome']} dserr={result['dserr']['status']} ({root})",
        flush=True,
    )
    print(json.dumps(result["summary"], indent=2), flush=True)
    return 0 if result["verdict"] == "PASS" else 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--method", choices=("baseline", "native"), default="native")
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--probe", type=Path, default=DEFAULT_PROBE)
    ap.add_argument("--repeats", type=int, default=10)
    ap.add_argument("--max-segment-px", type=int, default=0)
    ap.add_argument("--with-negative-controls", action="store_true")
    ap.add_argument("--with-restart-isolation", action="store_true")
    ap.add_argument(
        "--artifact-dir",
        type=Path,
        default=session.E2E_DIR / "artifacts" / f"gestures-228-{time.strftime('%Y%m%d-%H%M%S')}-{secrets.token_hex(4)}",
    )
    args = ap.parse_args(argv)
    return run_suite(args)


if __name__ == "__main__":
    raise SystemExit(main())
