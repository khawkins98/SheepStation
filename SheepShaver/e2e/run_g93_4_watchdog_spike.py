#!/usr/bin/env python3
"""Spike 2 (G93-4): Watchdog liveness, cooperative cancellation, and read-only host stack sampling.

Empirically compares observable host liveness and stall signals on Mac OS 9.2.2
(v02.28, Coherent VM-on, 1 CPU) across:
  - Healthy compute (including missing WaitNextEvent heartbeat + AltiVec Fractal Carbon)
  - Modal dialog (Alert/modal=1) and open menu tracking
  - Mid-Toolbox synchronous wait (Delay)
  - Intentional PPC spin (MSR[EE]=1)
  - Intentional MSR[EE]=0 spin (HangState / [CLASSIC-WATCH] trigger + recovery)
  - Bounded and unbounded 68k DR spins (uncertainty / blind-spot characterization)
  - 10/10 voluntary cooperative cancellations per supported lane (Serial + MPCreateTask)

Uses [dev_only] RPC_METHOD_CPU_STATE_SNAPSHOT (44) and RPC_METHOD_READ_MEMORY (15)
strictly as diagnostic spike instrumentation alongside UI_SNAPSHOT (17),
SUBSCRIBE_EVENTS (48), and offline pef_traceback_scan.py. Never triggers or
recommends forced guest-process kills.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict
import json
import os
from pathlib import Path
import queue
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
DIAG = TOOLS / "diagnostics"
for _p in (HERE, TOOLS, TOOLS / "core", DIAG):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import pef_traceback_scan as pts  # noqa: E402
from sheeplib.dumps import dumps_root  # noqa: E402
import watchdog_stack_sampler as wss  # noqa: E402
from sse2e import (  # noqa: E402
    drive,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    guards,
    journey,
    menus,
    native_nvram,
    rpc,
    session,
    shutdown_wait,
    system_alert,
    uidump,
    vm_policy,
)
from sse2e.driver import UiDriver  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"
DEFAULT_IMPORT_DISK = Path("/Users/Shared/macemu/macos922-import-source.dsk")
DEFAULT_REF_DISK = Path("/Users/Shared/macemu/macos922-ref-20261229.dsk")
DEFAULT_ARTIFACTS = dumps_root() / "os93-beta1-20261230" / "spike-2-watchdog"
RETRO68_IMAGE = "sheepstation-retro68:1c2b91c703f2f60413acc60a6cfc2cb10f11d7c8"
PROBE_SRC_DIR = DIAG / "watchdog_probe"
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"
SHEEP = TOOLS / "sheep"

MAC_KEYCODES = {
    "1": 0x12,
    "2": 0x13,
    "3": 0x14,
    "4": 0x15,
    "5": 0x17,
    "6": 0x16,
    "7": 0x1A,
    "8": 0x1C,
    "9": 0x19,
    ".": 0x2F,
    "esc": 0x35,
    "return": 0x24,
    "q": 0x0C,
    "cmd": 0x37,
}


def build_watchdog_probe(build_dir: Path) -> dict[str, Path]:
    """Build WatchdogProbe (.bin + .pef) via pinned Retro68 Docker container."""
    build_dir.mkdir(parents=True, exist_ok=True)
    bin_path = build_dir / "WatchdogProbe.bin"
    pef_path = build_dir / "WatchdogProbe.pef"
    src_mtime = max(
        (PROBE_SRC_DIR / name).stat().st_mtime
        for name in ("watchdog_probe.c", "watchdog_probe.r", "CMakeLists.txt")
    )
    if (
        bin_path.is_file()
        and pef_path.is_file()
        and bin_path.stat().st_mtime >= src_mtime
    ):
        return {"bin": bin_path, "pef": pef_path}
    cmd = [
        "docker", "run", "--rm", "--platform", "linux/amd64",
        "-v", f"{PROBE_SRC_DIR}:/src:ro",
        "-v", f"{build_dir}:/out",
        RETRO68_IMAGE,
        "sh", "-lc",
        (
            "set -e; cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release "
            "-DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake "
            "&& cmake --build /out"
        ),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False, timeout=240)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Retro68 WatchdogProbe build failed (rc={proc.returncode}):\n"
            f"{proc.stdout}\n{proc.stderr}"
        )
    if not bin_path.is_file() or not pef_path.is_file():
        raise RuntimeError("WatchdogProbe build did not produce .bin and .pef")
    return {"bin": bin_path, "pef": pef_path}


def build_testout_disk(work: Path, app_bin: Path) -> Path:
    """Create a writable 64 MiB wrapped HFS TestOut disk carrying WatchdogProbe."""
    tools = {name: shutil.which(name) for name in ("hformat", "hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")

    bare = work / "testout.hfs"
    wrapped = work / "testout.dsk"
    with bare.open("wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    subprocess.run([str(tools["hformat"]), "-f", "-l", "TestOut", str(bare)],
                   check=True, capture_output=True, text=True)
    with bare.open("r+b") as fh:
        fh.write(b"LK")

    hfs_home = work / "hfs-home"
    hfs_home.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    subprocess.run([str(tools["hmount"]), str(bare)], env=env, check=True, capture_output=True, text=True)
    try:
        subprocess.run([str(tools["hcopy"]), "-m", str(app_bin), ":WatchdogProbe"],
                       env=env, check=True, capture_output=True, text=True)
    finally:
        subprocess.run([str(tools["humount"])], env=env, capture_output=True, text=True)

    subprocess.run([str(SHEEP), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
                   check=True, capture_output=True, text=True)
    return wrapped


def read_testout_log(disk: Path, work: Path) -> str:
    """Read :watchdog_probe.txt from TestOut disk offline via hfsutils."""
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    hfs_home = work / "hfs-read"
    hfs_home.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    subprocess.run([str(tools["hmount"]), str(disk), "1"], env=env, check=True, capture_output=True, text=True)
    out_txt = work / "watchdog_probe.txt"
    try:
        subprocess.run([str(tools["hcopy"]), "-r", ":watchdog_probe.txt", str(out_txt)],
                       env=env, check=True, capture_output=True, text=True)
    finally:
        subprocess.run([str(tools["humount"])], env=env, capture_output=True, text=True)
    return out_txt.read_text(encoding="mac_roman", errors="replace")


class EventWatcher:
    """Background ConsoleEvent subscriber capturing hang_state transitions."""

    def __init__(self, socket_path: Path):
        self._client = rpc.RpcClient.connect(socket_path, timeout=10.0)
        self._client._stream.settimeout(0.5)
        self._client.subscribe_events()
        self._stop = threading.Event()
        self.events: list[dict[str, Any]] = []
        self.hang_active = False
        self._lock = threading.Lock()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                ev = self._client.read_event()
            except (rpc.RpcTimeoutError, TimeoutError):
                continue
            except Exception:
                break
            ev["host_ts"] = round(time.monotonic(), 4)
            with self._lock:
                self.events.append(ev)
                if ev.get("event") == "hang_state":
                    self.hang_active = bool(ev.get("hanging"))

    def is_hanging(self) -> bool:
        with self._lock:
            return self.hang_active

    def hang_events(self) -> list[dict[str, Any]]:
        with self._lock:
            return [dict(e) for e in self.events if e.get("event") == "hang_state"]

    def close(self) -> None:
        self._stop.set()
        try:
            self._client.close()
        except Exception:
            pass
        self._thread.join(timeout=2.0)


def _send_mac_key(diag_client: rpc.RpcClient, key: str, *, cmd: bool = False) -> None:
    code = MAC_KEYCODES[key]
    if cmd:
        diag_client.input_key(MAC_KEYCODES["cmd"], True)
        time.sleep(0.03)
    diag_client.input_key(code, True)
    time.sleep(0.05)
    diag_client.input_key(code, False)
    if cmd:
        time.sleep(0.03)
        diag_client.input_key(MAC_KEYCODES["cmd"], False)


def _sample_window(
    diag_client: rpc.RpcClient,
    watcher: EventWatcher,
    symbol_cache: dict[int, tuple[str | None, int | None, str]],
    *,
    duration_s: float,
    interval_s: float = 0.5,
    ui_snapshot_enabled: bool = True,
    menu_open: bool = False,
) -> list[wss.WatchdogSample]:
    samples: list[wss.WatchdogSample] = []
    deadline = time.monotonic() + duration_s
    while time.monotonic() < deadline:
        s = wss.sample_watchdog_once(
            diag_client,
            hang_state_active=watcher.is_hanging(),
            symbol_cache=symbol_cache,
            walk_stack=True,
            ui_snapshot_enabled=ui_snapshot_enabled,
        )
        if menu_open:
            s = wss.WatchdogSample(
                timestamp_s=s.timestamp_s,
                cpu=s.cpu,
                stack=s.stack,
                hang_state_active=s.hang_state_active,
                modal_awaiting_input=s.modal_awaiting_input,
                modal_reason=s.modal_reason,
                menu_open=True,
                ui_ticks=s.ui_ticks,
                ui_foreground=s.ui_foreground,
                ui_snapshot_ok=s.ui_snapshot_ok,
            )
        samples.append(s)
        rem = deadline - time.monotonic()
        if rem <= 0:
            break
        time.sleep(min(interval_s, rem))
    return samples


def _shutdown_from_finder(
    guest: session.GuestSession,
    console: Any,
    snapshot_fn: Any = None,
) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    from sse2e import hilite, waits
    snap = waits.wait_for_snapshot(
        snapshot_fn or guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder before Shut Down",
        timeout=60,
        snapshot_timeout=15.0,
        lease=runner,
        alive=runner.is_running,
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


def _collect_log_receipts(log_text: str) -> dict[str, Any]:
    dserr = failure_bundle.analyze_dserr(log_text)
    vm = vm_policy.read(log_text).to_dict()
    vm["failures"] = vm_policy.policy_failures(log_text)
    classic_watch = [ln.strip() for ln in log_text.splitlines() if "[CLASSIC-WATCH]" in ln]
    vm_state_lines = [ln.strip() for ln in log_text.splitlines() if "[VM-STATE]" in ln]
    return {
        "dserr": asdict(dserr),
        "vm_policy": vm,
        "vm_state_lines": vm_state_lines,
        "classic_watch_lines": classic_watch,
        "bootLogReceipts": fast_path.receipts(log_text, runner="g93-4-watchdog-spike", best_effort_warning=True),
    }


def run_probe_matrix_arm(
    *,
    arm_name: str,
    capability: str,
    system_disk: Path,
    probe_bin: Path,
    artifacts_dir: Path,
    include_spin_ee0: bool = True,
    include_bounded_dr: bool = True,
) -> dict[str, Any]:
    """Run full Spike 2 WatchdogProbe matrix on one capability arm (enhanced or faithful)."""
    arm_dir = artifacts_dir / arm_name
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f"ns-g93-4-{arm_name}-"))
    testout_dsk = build_testout_disk(work, probe_bin)
    clone_disk = work / "system.dsk"
    session.clone_disk(system_disk, clone_disk)

    out: dict[str, Any] = {
        "arm": arm_name,
        "capability": capability,
        "profile": PROFILE,
        "system_source": str(system_disk),
        "verdict": "UNMEASURED",
        "episodes": {},
        "cancellations": {},
    }
    sym_cache: dict[int, tuple[str | None, int | None, str]] = {}

    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-4-{arm_name}-{secrets.token_hex(3)}"
                return runner

            guest = session.GuestSession(
                clone_disk,
                arm_dir / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": capability,
                    "NS_M18_2337_CPU_SNAPSHOT": "1",
                    "NS_UI_AUTH": "1",
                    "NS_UI_FOREGROUND_SNAPSHOT": "1",
                    "NS_UI_PROCESS_CENSUS": "1",
                    "NS_UI_DIALOG_TEXT": "1",
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(testout_dsk),
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                },
                foreground_qualified=True,
                finder_shadow=False,
                timeout=420,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            out["lease"] = guest.lease_identity.to_dict()
            _, provenance, _ = journey.validate_provenance(guest)
            out["provenance"] = provenance

            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Finder READY missing")
            time.sleep(3.0)
            console = guest.attach_console()
            sock_path = rpc.socket_path_from_log(guest.log_text())
            if sock_path is None:
                raise RuntimeError("RPC socket path not found in boot.log")
            watcher = EventWatcher(sock_path)
            stack.callback(watcher.close)
            diag = rpc.RpcClient.connect(sock_path, timeout=10.0)
            stack.callback(diag.close)
            ui_rpc = rpc.RpcClient.connect(sock_path, timeout=10.0)
            ui_rpc._stream.settimeout(15.0)
            stack.callback(ui_rpc.close)

            probe_allowed = (
                system_alert.Allowed(
                    "WatchdogProbe", "", "requested WatchdogProbe modal Alert 128"
                ),
            )
            driver = UiDriver(
                session=guest,
                console=console,
                artifacts_dir=arm_dir,
                guard_pipeline=guards.default_pipeline(
                    allow=system_alert.ALLOWLIST + probe_allowed,
                    expected_dialogs=probe_allowed,
                ),
            )
            driver.use_rpc_snapshots(ui_rpc)

            # Launch WatchdogProbe from TestOut.
            finder_ui.open_app(
                driver,
                "WatchdogProbe",
                folder_path=("TestOut",),
                title_contains="WatchdogProbe",
                timeout=60.0,
            )
            console.capture(arm_dir / "01-probe-launched.png")

            # 1. Lane 1: 10/10 Serial voluntary cooperative cancellations (Esc / Cmd-.)
            serial_cycles: list[dict[str, Any]] = []
            serial_samples: list[wss.WatchdogSample] = []
            for idx in range(10):
                t_start = time.monotonic()
                _send_mac_key(diag, "1")
                time.sleep(0.35)
                s = wss.sample_watchdog_once(diag, hang_state_active=watcher.is_hanging(), symbol_cache=sym_cache)
                serial_samples.append(s)
                use_cmd_dot = (idx % 2 == 1)
                t_cancel = time.monotonic()
                _send_mac_key(diag, "." if use_cmd_dot else "esc", cmd=use_cmd_dot)
                time.sleep(0.25)
                cancel_ms = (time.monotonic() - t_cancel) * 1000.0
                serial_cycles.append({
                    "cycle": idx + 1,
                    "method": "Cmd-." if use_cmd_dot else "Esc",
                    "cancel_turn_ms": round(cancel_ms, 2),
                    "hang_state": watcher.is_hanging(),
                    "cpu_status": s.cpu.status,
                    "pc": f"0x{s.cpu.pc:08x}" if s.cpu.pc is not None else None,
                })
            out["cancellations"]["serial"] = {
                "attempted": 10,
                "cycles": serial_cycles,
                "verdict": wss.classify_episode(serial_samples, hang_events=watcher.hang_events()).to_dict(),
                "samples": [s.to_dict() for s in serial_samples[:3]],
            }

            # 2. Lane 2: 10/10 MPCreateTask voluntary cooperative cancellations (Esc / Cmd-.)
            mp_cycles: list[dict[str, Any]] = []
            mp_samples: list[wss.WatchdogSample] = []
            for idx in range(10):
                _send_mac_key(diag, "2")
                time.sleep(0.35)
                s = wss.sample_watchdog_once(diag, hang_state_active=watcher.is_hanging(), symbol_cache=sym_cache)
                mp_samples.append(s)
                use_cmd_dot = (idx % 2 == 1)
                t_cancel = time.monotonic()
                _send_mac_key(diag, "." if use_cmd_dot else "esc", cmd=use_cmd_dot)
                time.sleep(0.25)
                cancel_ms = (time.monotonic() - t_cancel) * 1000.0
                mp_cycles.append({
                    "cycle": idx + 1,
                    "method": "Cmd-." if use_cmd_dot else "Esc",
                    "cancel_turn_ms": round(cancel_ms, 2),
                    "hang_state": watcher.is_hanging(),
                    "cpu_status": s.cpu.status,
                    "pc": f"0x{s.cpu.pc:08x}" if s.cpu.pc is not None else None,
                })
            out["cancellations"]["mp_task"] = {
                "attempted": 10,
                "cycles": mp_cycles,
                "verdict": wss.classify_episode(mp_samples, hang_events=watcher.hang_events()).to_dict(),
                "samples": [s.to_dict() for s in mp_samples[:3]],
            }

            # 3. Missing-heartbeat healthy compute (5 s without WaitNextEvent)
            _send_mac_key(diag, "3")
            time.sleep(0.2)
            no_wne_samples = _sample_window(diag, watcher, sym_cache, duration_s=4.0, interval_s=0.5, ui_snapshot_enabled=False)
            time.sleep(1.5)  # let 5 s compute finish cleanly
            out["episodes"]["healthy_no_heartbeat"] = {
                "verdict": wss.classify_episode(no_wne_samples, hang_events=watcher.hang_events(), missing_heartbeat=True).to_dict(),
                "samples": [s.to_dict() for s in no_wne_samples],
            }

            # 4. Modal dialog (Alert 128, modal=1)
            _send_mac_key(diag, "4")
            time.sleep(0.6)
            console.capture(arm_dir / "02-modal-alert.png")
            modal_samples = _sample_window(diag, watcher, sym_cache, duration_s=2.0, interval_s=0.5, ui_snapshot_enabled=True)
            _send_mac_key(diag, "return")
            time.sleep(0.5)
            out["episodes"]["modal_dialog"] = {
                "verdict": wss.classify_episode(modal_samples, hang_events=watcher.hang_events()).to_dict(),
                "samples": [s.to_dict() for s in modal_samples],
            }

            # 5. Menu open (menu tracking held 2.5 s)
            snap_menu = driver.snapshot(enforce_guards=False)
            file_menu = snap_menu.menu_bar.menu("File") if snap_menu.menu_bar else None
            if file_menu is not None:
                mx = (file_menu.left + file_menu.title_right) // 2
                uidump.sync_guest_geometry(console, snap_menu)
                diag.input_pointer(mx, 10)
                time.sleep(0.05)
                diag.input_button(0, True)
                time.sleep(0.3)
                console.capture(arm_dir / "03-menu-open.png")
                menu_samples = _sample_window(diag, watcher, sym_cache, duration_s=2.0, interval_s=0.5, ui_snapshot_enabled=False, menu_open=True)
                diag.input_button(0, False)
                time.sleep(0.2)
                diag.input_pointer(300, 200)
                time.sleep(0.1)
                diag.input_button(0, True)
                diag.input_button(0, False)
                time.sleep(0.3)
                out["episodes"]["menu_open"] = {
                    "verdict": wss.classify_episode(menu_samples, hang_events=watcher.hang_events(), menu_tracking_observed=True).to_dict(),
                    "samples": [s.to_dict() for s in menu_samples],
                }

            # 6. Mid-Toolbox Delay(480) (~8 s)
            _send_mac_key(diag, "5")
            time.sleep(0.3)
            delay_samples = _sample_window(diag, watcher, sym_cache, duration_s=6.0, interval_s=0.75, ui_snapshot_enabled=False)
            time.sleep(3.0)
            out["episodes"]["mid_toolbox_delay"] = {
                "verdict": wss.classify_episode(delay_samples, hang_events=watcher.hang_events()).to_dict(),
                "samples": [s.to_dict() for s in delay_samples],
            }

            # 7. PPC tight spin MSR[EE]=1 (6 s)
            _send_mac_key(diag, "6")
            time.sleep(0.3)
            ppc_ee1_samples = _sample_window(diag, watcher, sym_cache, duration_s=3.6, interval_s=0.6, ui_snapshot_enabled=False)
            time.sleep(3.0)
            out["episodes"]["ppc_spin_ee1"] = {
                "verdict": wss.classify_episode(ppc_ee1_samples, hang_events=watcher.hang_events()).to_dict(),
                "samples": [s.to_dict() for s in ppc_ee1_samples],
            }

            # 8. PPC spin MSR[EE]=0 (13 s -> crosses 10 s HangState threshold, then recovers)
            if include_spin_ee0:
                pre_hang_count = len(watcher.hang_events())
                _send_mac_key(diag, "7")
                time.sleep(0.5)
                ee0_samples = _sample_window(diag, watcher, sym_cache, duration_s=13.5, interval_s=1.0, ui_snapshot_enabled=False)
                time.sleep(1.5)
                out["episodes"]["ppc_spin_ee0"] = {
                    "verdict": wss.classify_episode(ee0_samples, hang_events=watcher.hang_events()[pre_hang_count:]).to_dict(),
                    "hang_events_during_episode": watcher.hang_events()[pre_hang_count:],
                    "samples": [s.to_dict() for s in ee0_samples],
                }

            # 9. Bounded 68k DR spin
            if include_bounded_dr:
                pre_dr_hang_count = len(watcher.hang_events())
                _send_mac_key(diag, "8")
                time.sleep(0.15)
                dr_samples = _sample_window(diag, watcher, sym_cache, duration_s=2.4, interval_s=0.4, ui_snapshot_enabled=False)
                # Wait until 68k DR bounded loop returns to PPC event loop before quit_to_finder.
                dr_wait_deadline = time.monotonic() + 25.0
                while time.monotonic() < dr_wait_deadline:
                    c_chk = wss.sample_cpu_state(diag)
                    if c_chk.status == "CAPTURED" and c_chk.pc_region != "68k_dr_arena":
                        try:
                            diag.ui_snapshot()
                            break
                        except Exception:
                            pass
                    time.sleep(0.25)
                out["episodes"]["dr_68k_bounded_spin"] = {
                    "verdict": wss.classify_episode(dr_samples, hang_events=watcher.hang_events()[pre_dr_hang_count:]).to_dict(),
                    "samples": [s.to_dict() for s in dr_samples],
                }

            # Cleanly quit WatchdogProbe & shut down Mac OS 9.2.2
            # Use a fresh ui_rpc socket so quit_to_finder cannot observe any prior reply.
            ui_rpc_quit = rpc.RpcClient.connect(sock_path, timeout=15.0)
            ui_rpc_quit._stream.settimeout(15.0)
            stack.callback(ui_rpc_quit.close)
            driver.use_rpc_snapshots(ui_rpc_quit)
            finder_ui.quit_to_finder(driver, app_name="WatchdogProbe", timeout=30.0)
            console.capture(arm_dir / "04-finder-after-quit.png")
            final_log, shutdown_info = _shutdown_from_finder(guest, console, driver.snapshot)
            guest.runner.copy_artifacts(arm_dir)

            out["all_hang_events"] = watcher.hang_events()
            out["shutdown"] = shutdown_info
            out.update(_collect_log_receipts(final_log))

        # Parse guest journal from TestOut offline
        probe_log = read_testout_log(testout_dsk, work)
        (arm_dir / "watchdog_probe.txt").write_text(probe_log, encoding="utf-8")
        out["guest_probe_log"] = probe_log
        out["guest_serial_cancels"] = probe_log.count("SERIAL_CANCELLED")
        out["guest_mp_cancels"] = probe_log.count("MP_CANCELLED")
        out["verdict"] = (
            "PASS"
            if (
                out["shutdown"].get("powerdown") is True
                and out["dserr"]["status"] == "clean"
                and not out["vm_policy"]["failures"]
                and out["guest_serial_cancels"] == 10
                and out["guest_mp_cancels"] == 10
            )
            else "FAIL"
        )
    except Exception as exc:
        out["verdict"] = "FAIL"
        out["error"] = f"{type(exc).__name__}: {exc}"
        try:
            probe_log = read_testout_log(testout_dsk, work)
            (arm_dir / "watchdog_probe.txt").write_text(probe_log, encoding="utf-8")
            out["guest_probe_log"] = probe_log
        except Exception:
            pass
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return out


def run_ee0_stall_arm(
    *,
    capability: str,
    system_disk: Path,
    probe_bin: Path,
    artifacts_dir: Path,
) -> dict[str, Any]:
    """Disposable fault-injection arm for 13s MSR[EE]=0 stall + HangState recovery.

    EnterSupervisorMode() is one-way in Mac OS 9 (subsequent ExitToShell stalls
    NanoKernel at 0x00f26b18/MSR=0x00003000), so this episode runs in its own
    disposable boot after confirming HangState=1 -> HangState=0 -> live WNE
    recovery via ui_snapshot().
    """
    arm_name = f"{capability}-ee0-stall"
    arm_dir = artifacts_dir / arm_name
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f"ns-g93-4-{capability}-ee0-"))
    testout_dsk = build_testout_disk(work, probe_bin)
    clone_disk = work / "system.dsk"
    session.clone_disk(system_disk, clone_disk)
    out: dict[str, Any] = {"arm": arm_name, "capability": capability, "verdict": "UNMEASURED"}
    sym_cache: dict[int, tuple[str | None, int | None, str]] = {}

    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-4-ee0-{capability[:3]}-{secrets.token_hex(3)}"
                return runner

            guest = session.GuestSession(
                clone_disk,
                arm_dir / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": capability,
                    "NS_M18_2337_CPU_SNAPSHOT": "1",
                    "NS_UI_AUTH": "1",
                    "NS_UI_FOREGROUND_SNAPSHOT": "1",
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(testout_dsk),
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                },
                foreground_qualified=True,
                finder_shadow=False,
                timeout=300,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            out["lease"] = guest.lease_identity.to_dict()
            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Finder READY missing")
            time.sleep(3.0)
            console = guest.attach_console()
            sock_path = rpc.socket_path_from_log(guest.log_text())
            if sock_path is None:
                raise RuntimeError("RPC socket path not found in boot.log")
            watcher = EventWatcher(sock_path)
            stack.callback(watcher.close)
            diag = rpc.RpcClient.connect(sock_path, timeout=10.0)
            stack.callback(diag.close)
            ui_rpc = rpc.RpcClient.connect(sock_path, timeout=15.0)
            ui_rpc._stream.settimeout(15.0)
            stack.callback(ui_rpc.close)
            driver = UiDriver(
                session=guest,
                console=console,
                artifacts_dir=arm_dir,
                guard_pipeline=guards.default_pipeline(allow=system_alert.ALLOWLIST),
            )
            driver.use_rpc_snapshots(ui_rpc)

            finder_ui.open_app(driver, "WatchdogProbe", folder_path=("TestOut",), title_contains="WatchdogProbe", timeout=60.0)
            pre_hang_count = len(watcher.hang_events())
            _send_mac_key(diag, "7")
            time.sleep(0.5)
            samples = _sample_window(diag, watcher, sym_cache, duration_s=14.0, interval_s=1.0, ui_snapshot_enabled=False)
            time.sleep(1.5)
            console.capture(arm_dir / "01-ee0-recovered.png")
            hang_events = watcher.hang_events()[pre_hang_count:]
            verdict = wss.classify_episode(samples, hang_events=hang_events)
            log_text = guest.log_text()
            guest.runner.copy_artifacts(arm_dir)
            clear_idx = log_text.rfind("[CLASSIC-WATCH] hanging=0")
            post_clear_log = log_text[clear_idx:] if clear_idx >= 0 else ""
            recovered_wne = "[APP] frontApp='WatchdogProbe'" in post_clear_log
            out["episode"] = {
                "verdict": verdict.to_dict(),
                "hang_events_during_episode": hang_events,
                "recovered_wne_after_hang_clear": recovered_wne,
                "samples": [s.to_dict() for s in samples],
            }
            out.update(_collect_log_receipts(log_text))
            saw_hang_1 = any(bool(e.get("hanging")) for e in hang_events)
            saw_hang_0 = any(not bool(e.get("hanging")) for e in hang_events)
            out["verdict"] = (
                "PASS"
                if (
                    verdict.classification == "STALLED_MASKED_DEC"
                    and not verdict.force_quit_recommended
                    and saw_hang_1
                    and saw_hang_0
                    and recovered_wne
                    and out["dserr"]["status"] == "clean"
                )
                else "FAIL"
            )
    except Exception as exc:
        out["verdict"] = "FAIL"
        out["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return out


def run_dr_infinite_blindspot_arm(
    *,
    system_disk: Path,
    probe_bin: Path,
    artifacts_dir: Path,
) -> dict[str, Any]:
    """Disposable boot testing unbounded 68k DR BRA.S * blind spot."""
    arm_dir = artifacts_dir / "enhanced-dr-infinite-blindspot"
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="ns-g93-4-drinf-"))
    testout_dsk = build_testout_disk(work, probe_bin)
    clone_disk = work / "system.dsk"
    session.clone_disk(system_disk, clone_disk)
    out: dict[str, Any] = {"arm": "enhanced-dr-infinite-blindspot", "verdict": "UNMEASURED"}
    sym_cache: dict[int, tuple[str | None, int | None, str]] = {}

    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-4-drinf-{secrets.token_hex(3)}"
                return runner

            guest = session.GuestSession(
                clone_disk,
                arm_dir / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_M18_2337_CPU_SNAPSHOT": "1",
                    "NS_UI_AUTH": "1",
                    "NS_UI_FOREGROUND_SNAPSHOT": "1",
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(testout_dsk),
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                },
                foreground_qualified=True,
                finder_shadow=False,
                timeout=300,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            out["lease"] = guest.lease_identity.to_dict()
            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Finder READY missing")
            time.sleep(3.0)
            console = guest.attach_console()
            sock_path = rpc.socket_path_from_log(guest.log_text())
            if sock_path is None:
                raise RuntimeError("RPC socket path not found in boot.log")
            watcher = EventWatcher(sock_path)
            stack.callback(watcher.close)
            diag = rpc.RpcClient.connect(sock_path, timeout=10.0)
            stack.callback(diag.close)
            ui_rpc = rpc.RpcClient.connect(sock_path, timeout=15.0)
            ui_rpc._stream.settimeout(15.0)
            stack.callback(ui_rpc.close)
            about_allowed = (
                system_alert.Allowed(
                    "AltiVec Fractal Carbon", "", "requested About Parallel Fractal Demo dialog"
                ),
            )
            driver = UiDriver(
                session=guest,
                console=console,
                artifacts_dir=arm_dir,
                guard_pipeline=guards.default_pipeline(
                    allow=system_alert.ALLOWLIST + about_allowed,
                    expected_dialogs=about_allowed,
                ),
            )
            driver.use_rpc_snapshots(ui_rpc)

            finder_ui.open_app(driver, "WatchdogProbe", folder_path=("TestOut",), title_contains="WatchdogProbe", timeout=60.0)
            _send_mac_key(diag, "9")
            time.sleep(0.5)
            samples = _sample_window(diag, watcher, sym_cache, duration_s=5.0, interval_s=1.0, ui_snapshot_enabled=False)
            verdict = wss.classify_episode(samples, hang_events=watcher.hang_events())
            log_text = guest.log_text()
            guest.runner.copy_artifacts(arm_dir)
            out["episode"] = {"verdict": verdict.to_dict(), "samples": [s.to_dict() for s in samples]}
            out["hang_events"] = watcher.hang_events()
            out.update(_collect_log_receipts(log_text))
            out["verdict"] = (
                "PASS"
                if verdict.classification in ("CPU_UNSERVICED_OR_DR_SPIN", "SUSPECTED_68K_DR_SPIN")
                and verdict.uncertain
                else "FAIL"
            )
    except Exception as exc:
        out["verdict"] = "FAIL"
        out["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return out


def run_real_app_fractal_arm(
    *,
    ref_disk: Path,
    artifacts_dir: Path,
) -> dict[str, Any]:
    """Verify 0 false-positive hangs on real AltiVec Fractal Carbon compute + About modal + menu."""
    arm_dir = artifacts_dir / "enhanced-ref922-fractal-carbon"
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="ns-g93-4-fractal-"))
    clone_disk = work / "system.dsk"
    session.clone_disk(ref_disk, clone_disk)
    out: dict[str, Any] = {"arm": "enhanced-ref922-fractal-carbon", "capability": "enhanced", "verdict": "UNMEASURED"}
    sym_cache: dict[int, tuple[str | None, int | None, str]] = {}

    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-4-fc-{secrets.token_hex(3)}"
                return runner

            guest = session.GuestSession(
                clone_disk,
                arm_dir / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_M18_2337_CPU_SNAPSHOT": "1",
                    "NS_UI_AUTH": "1",
                    "NS_UI_FOREGROUND_SNAPSHOT": "1",
                    "NS_UI_PROCESS_CENSUS": "1",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                },
                foreground_qualified=True,
                finder_shadow=False,
                timeout=360,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            out["lease"] = guest.lease_identity.to_dict()
            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Finder READY missing")
            time.sleep(3.0)
            console = guest.attach_console()
            sock_path = rpc.socket_path_from_log(guest.log_text())
            if sock_path is None:
                raise RuntimeError("RPC socket path not found in boot.log")
            watcher = EventWatcher(sock_path)
            stack.callback(watcher.close)
            diag = rpc.RpcClient.connect(sock_path, timeout=10.0)
            stack.callback(diag.close)
            ui_rpc = rpc.RpcClient.connect(sock_path, timeout=15.0)
            ui_rpc._stream.settimeout(15.0)
            stack.callback(ui_rpc.close)
            about_allowed = (
                system_alert.Allowed(
                    "AltiVec Fractal Carbon", "", "requested About Parallel Fractal Demo dialog"
                ),
            )
            driver = UiDriver(
                session=guest,
                console=console,
                artifacts_dir=arm_dir,
                guard_pipeline=guards.default_pipeline(
                    allow=system_alert.ALLOWLIST + about_allowed,
                    expected_dialogs=about_allowed,
                ),
            )
            driver.use_rpc_snapshots(ui_rpc)

            finder_ui.open_app(
                driver,
                "AltiVec Fractal Carbon",
                folder_path=("untitled", "Benchmarks"),
                app_process_name="AltiVec Fractal Carbon",
                timeout=60.0,
            )
            fc_samples = _sample_window(diag, watcher, sym_cache, duration_s=4.0, interval_s=0.5, ui_snapshot_enabled=True)
            console.capture(arm_dir / "01-fractal-compute.png")

            # Open About modal via Apple menu shortcut or menu item
            snap_fc = driver.snapshot(enforce_guards=False)
            apple_menu = snap_fc.menu_bar.menu("Apple") if snap_fc.menu_bar else None
            modal_samples: list[wss.WatchdogSample] = []
            if apple_menu and apple_menu.items:
                menus.select_menu(driver, "Apple", apple_menu.items[0].text, allow_shortcut=True, snapshot=snap_fc)
                time.sleep(0.5)
                modal_samples = _sample_window(diag, watcher, sym_cache, duration_s=1.5, interval_s=0.5, ui_snapshot_enabled=True)
                console.capture(arm_dir / "02-fractal-about-modal.png")
                _send_mac_key(diag, "return")
                time.sleep(0.4)

            finder_ui.quit_to_finder(driver, app_name="AltiVec Fractal Carbon", save_policy="discard", timeout=30.0)
            final_log, shutdown_info = _shutdown_from_finder(guest, console, driver.snapshot)
            guest.runner.copy_artifacts(arm_dir)

            out["episodes"] = {
                "fractal_healthy_compute": {
                    "verdict": wss.classify_episode(fc_samples, hang_events=watcher.hang_events()).to_dict(),
                    "samples": [s.to_dict() for s in fc_samples],
                },
                "fractal_about_modal": {
                    "verdict": wss.classify_episode(modal_samples, hang_events=watcher.hang_events()).to_dict(),
                    "samples": [s.to_dict() for s in modal_samples],
                },
            }
            out["all_hang_events"] = watcher.hang_events()
            out["shutdown"] = shutdown_info
            out.update(_collect_log_receipts(final_log))
            out["verdict"] = (
                "PASS"
                if (
                    out["shutdown"].get("powerdown") is True
                    and out["dserr"]["status"] == "clean"
                    and not out["all_hang_events"]
                )
                else "FAIL"
            )
    except Exception as exc:
        out["verdict"] = "FAIL"
        out["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--import-disk", type=Path, default=DEFAULT_IMPORT_DISK)
    parser.add_argument("--ref-disk", type=Path, default=DEFAULT_REF_DISK)
    parser.add_argument("--artifacts", type=Path, default=DEFAULT_ARTIFACTS)
    parser.add_argument(
        "--arms",
        default="enhanced,faithful,fractal,ee0-enhanced,ee0-faithful,dr-infinite",
        help="Comma-separated arms to run (enhanced,faithful,fractal,ee0-enhanced,ee0-faithful,dr-infinite)",
    )
    args = parser.parse_args()

    artifacts = args.artifacts.resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    build_dir = artifacts / "watchdog-probe-build"
    built = build_watchdog_probe(build_dir)

    # Save offline pef_traceback_scan.py output for WatchdogProbe.pef
    _, pef_sections, pef_funcs = pts.scan_bytes(built["pef"].read_bytes(), mode="pef")
    pef_scan_path = artifacts / "WatchdogProbe.pef.traceback.json"
    pef_scan_path.write_text(
        json.dumps({"mode": "pef", "sections": pef_sections, "functions": [asdict(f) for f in pef_funcs]}, indent=2) + "\n",
        encoding="utf-8",
    )

    selected = {a.strip() for a in args.arms.split(",") if a.strip()}
    results: dict[str, Any] = {
        "schema": "g93-4-spike2/1",
        "profile": PROFILE,
        "pef_traceback_json": str(pef_scan_path),
        "pef_function_count": len(pef_funcs),
        "arms": {},
    }

    if "enhanced" in selected:
        results["arms"]["enhanced"] = run_probe_matrix_arm(
            arm_name="enhanced-probe",
            capability="enhanced",
            system_disk=args.import_disk.resolve(strict=True),
            probe_bin=built["bin"],
            artifacts_dir=artifacts,
            include_spin_ee0=False,
        )
    if "faithful" in selected:
        results["arms"]["faithful"] = run_probe_matrix_arm(
            arm_name="faithful-probe",
            capability="faithful",
            system_disk=args.import_disk.resolve(strict=True),
            probe_bin=built["bin"],
            artifacts_dir=artifacts,
            include_spin_ee0=False,
        )
    if "fractal" in selected and args.ref_disk.is_file():
        results["arms"]["fractal"] = run_real_app_fractal_arm(
            ref_disk=args.ref_disk.resolve(strict=True),
            artifacts_dir=artifacts,
        )
    if "ee0-enhanced" in selected:
        results["arms"]["ee0_enhanced"] = run_ee0_stall_arm(
            capability="enhanced",
            system_disk=args.import_disk.resolve(strict=True),
            probe_bin=built["bin"],
            artifacts_dir=artifacts,
        )
    if "ee0-faithful" in selected:
        results["arms"]["ee0_faithful"] = run_ee0_stall_arm(
            capability="faithful",
            system_disk=args.import_disk.resolve(strict=True),
            probe_bin=built["bin"],
            artifacts_dir=artifacts,
        )
    if "dr-infinite" in selected:
        results["arms"]["dr_infinite"] = run_dr_infinite_blindspot_arm(
            system_disk=args.import_disk.resolve(strict=True),
            probe_bin=built["bin"],
            artifacts_dir=artifacts,
        )

    all_pass = bool(results["arms"]) and all(
        arm.get("verdict") == "PASS" for arm in results["arms"].values()
    )
    results["verdict"] = "PASS" if all_pass else "FAIL"
    out_json = artifacts / "spike2-results.json"
    out_json.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(f"SPIKE2-VERDICT: {results['verdict']} ({out_json})", flush=True)
    return 0 if all_pass else 1


if __name__ == "__main__":
    raise SystemExit(main())
