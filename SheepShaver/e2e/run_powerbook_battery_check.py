#!/usr/bin/env python3
"""Issue #10 Mac OS 9.2.2 (v02.28) PowerBook via-pmu & battery E2E gate.

Verifies the PowerBook3,2 laptop machine profile end-to-end on a private APFS
clone of an installed Mac OS 9.2.2 disk (by default [assets.disk-apps-922]):
  1. Device tree + ROM parcels: PowerBook3,2 / via-pmu / rtc / power-mgt / backlight.
  2. Live NS_BATTERY_TEST_FEED transitions across Control Strip Battery Monitor:
     - 65% AC charging -> 25% unplugged discharging -> 5% low-battery -> available=0.
     - Confirms PMU_SMART_BATTERY_STATE (0x6f) re-reads, visual Control Strip hash
       changes, and clean $AF0 state throughout.
  3. Energy Saver Control Panel & Apple System Profiler inspection via uidump + VNC.
  4. Authentic same-PID Finder Special -> Restart ([PMU] authentic guest RESET).
  5. Host SIGUSR1 graceful shutdown -> clean exit 0 ([PMU] authentic guest POWERDOWN).
  6. Optional Desktop (PowerMac3,1 / via-cuda) parity & zero-regression boot/shutdown.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
TOOLS_DIR = HERE.parent / "tools"
for p in (str(HERE), str(TOOLS_DIR)):
    if p not in sys.path:
        sys.path.insert(0, p)

from sse2e import (  # noqa: E402
    fast_path,
    finder,
    hilite,
    menus,
    newworld,
    runner,
    session,
    uidump,
)
from sse2e.vnc import Vnc
from sse2e.harness_boot import mark_test_boot  # noqa: E402
from sheeplib import assets as sheep_assets  # noqa: E402
import control_strip_frame as strip_frame  # noqa: E402


AF0_TRANSITION_RE = re.compile(r"\[UI-AUTH\] AF0-LIVE .*? from=(\S+) to=(\S+)")
PMU_SUMMARY_RE = re.compile(r"\[PMU\] cmds=(\d+).*smart_batt=(\d+).*unknown=(\d+)")


def _resolve_disk(system_arg: str | None) -> Path:
    if system_arg:
        p = Path(system_arg).expanduser().resolve()
        if not p.exists():
            raise FileNotFoundError(f"--system disk not found: {p}")
        return p
    resolved = sheep_assets.resolve("disk-apps-922")
    if not resolved or not Path(resolved.path).exists():
        raise FileNotFoundError(
            "asset [disk-apps-922] not available (pass --system or configure assets)"
        )
    return Path(resolved.path)


def _write_feed(
    path: Path,
    *,
    avail: int,
    present: int,
    ac: int,
    charging: int,
    percent: int,
    current_ma: int,
    voltage_mv: int,
    time_min: int = -1,
    lid_closed: int = 0,
) -> None:
    tmp = path.with_suffix(".tmp")
    tmp.write_text(
        f"available={avail}\n"
        f"present={present}\n"
        f"ac={ac}\n"
        f"charging={charging}\n"
        f"percent={percent}\n"
        f"current_ma={current_ma}\n"
        f"voltage_mv={voltage_mv}\n"
        f"time_min={time_min}\n"
        f"lid_closed={lid_closed}\n",
        encoding="ascii",
    )
    tmp.replace(path)


def _wait_for_run_dir(proc: runner.Runner, timeout: float = 1800.0) -> Path:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for line in proc.log_text().splitlines():
            bl = newworld.launch_log_from_line(line)
            if bl is not None:
                return bl.parent
        if proc.wait(0.1) is not None:
            raise RuntimeError("Emulator exited before publishing boot.log")
        time.sleep(0.5)
    raise TimeoutError(f"Timed out after {timeout:.0f}s waiting for boot.log / host lock")


def _wait_for_ready_count(proc: runner.Runner, count: int, timeout: float = 120.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        hits = proc.log_text().count("[READY] desktop settled")
        if hits >= count:
            return
        if proc.wait(0.1) is not None:
            raise RuntimeError(
                f"Emulator exited while waiting for [READY] #{count}; log tail:\n"
                + "\n".join(proc.log_text().splitlines()[-30:])
            )
        time.sleep(0.25)
    raise TimeoutError(f"Timed out waiting for [READY] #{count}")


def _check_af0_clean(log_text: str) -> None:
    for m in AF0_TRANSITION_RE.finditer(log_text):
        frm, to = m.group(1), m.group(2)
        if to not in ("0000", "ffff"):
            raise AssertionError(f"Guest hit unexpected $AF0 error code transition {frm} -> {to}")
    if "to=0000" not in log_text:
        raise AssertionError("No [UI-AUTH] AF0-LIVE to=0000 settled observation found")


def _strip_sha_and_width(vnc: Vnc, png_path: Path, prefix: Path) -> tuple[str, int]:
    vnc.capture(str(png_path))
    info = strip_frame.observe(png_path, prefix)
    return str(info["bodySha256"]), int(info["largestComponent"])


def _wait_strip_visible(vnc: Vnc, work_dir: Path, timeout: float = 20.0) -> tuple[str, int]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        sha, comp = _strip_sha_and_width(vnc, work_dir / "strip-init.png", work_dir / "strip-init")
        if comp >= 200:
            return sha, comp
        time.sleep(0.75)
    raise AssertionError("Control Strip never rendered visibly at bottom-left")


def _wait_strip_change(
    vnc: Vnc,
    work_dir: Path,
    tag: str,
    prev_sha: str,
    timeout: float = 12.0,
) -> tuple[str, int]:
    deadline = time.monotonic() + timeout
    last_sha, last_comp = prev_sha, 0
    while time.monotonic() < deadline:
        sha, comp = _strip_sha_and_width(vnc, work_dir / f"{tag}.png", work_dir / tag)
        last_sha, last_comp = sha, comp
        if sha != prev_sha and comp >= 200:
            return sha, comp
        time.sleep(0.6)
    raise AssertionError(
        f"Control Strip pixels did not change for {tag!r} (sha={last_sha}, width={last_comp})"
    )


def _dismiss_modal_if_present(vnc: Vnc, dump_dir: Path, work_dir: Path, tag: str) -> bool:
    try:
        snap = uidump.snapshot(dump_dir, timeout=4.0)
    except TimeoutError:
        return False
    front = snap.front_window()
    is_modal = bool(snap.modal_active or (front and front.is_dialog))
    if not is_modal:
        return False
    vnc.capture(str(work_dir / f"{tag}-modal.png"))
    title = front.title if front else "(no-window)"
    print(f"[{tag}] Dismissing modal/dialog front_window={title!r}", flush=True)
    vnc.key("return")
    time.sleep(1.0)
    return True


def _close_finder_windows(vnc: Vnc, dump_dir: Path, timeout: float = 30.0) -> None:
    deadline = time.monotonic() + timeout
    cse_streak = 0
    while time.monotonic() < deadline:
        snap_timeout = min(12.0, max(1.0, deadline - time.monotonic()))
        try:
            snap = uidump.snapshot(dump_dir, timeout=snap_timeout)
        except TimeoutError:
            # Brief WaitNextEvent pauses during window close zoom or app exit can exceed 6s.
            time.sleep(0.5)
            continue
        uidump.sync_guest_geometry(vnc, snap)
        proc = snap.foreground_process
        front_name = (proc.name if proc is not None else snap.raw.get("frontApp")) or ""
        if front_name == "Control Strip Extension":
            cse_streak += 1
            if cse_streak >= 3:
                vnc.click(580, 415, settle=0.4)
                cse_streak = 0
            else:
                time.sleep(0.25)
            continue
        cse_streak = 0
        if front_name != "Finder":
            # Quit Apple System Profiler rather than closing only its window so it never
            # stalls a subsequent Finder Special -> Restart waiting on an idle app.
            vnc.key("super-q" if front_name == "Apple System Profiler" else "super-w")
            time.sleep(0.5)
            continue
        visible = [
            w for w in snap.windows
            if w.visible and not w.is_dialog and w.title
            and w.role != "desktop"
            and w.window_class == "document"
            and (w.content_bounds.right - w.content_bounds.left) > 10
            and (w.content_bounds.bottom - w.content_bounds.top) > 10
        ]
        if not visible:
            return
        active_wins = [w for w in visible if w.active]
        if not active_wins:
            target = visible[0]
            sb_width = target.struct_bounds.right - target.struct_bounds.left
            click_x = target.struct_bounds.left + min(80, max(20, sb_width // 2))
            click_y = target.struct_bounds.top + 10
            vnc.click(click_x, click_y, settle=0.5)
            continue
        vnc.key("super-w")
        time.sleep(0.5)
    raise TimeoutError("Timed out closing open Finder windows")


def _inspect_panels(vnc: Vnc, proc: runner.Runner, dump_dir: Path, work_dir: Path, vol_name: str) -> None:
    alive = lambda: proc.wait(0.01) is None

    _close_finder_windows(vnc, dump_dir, timeout=45.0)
    print(f"[PANELS] Opening Energy Saver from volume {vol_name!r}...", flush=True)

    uidump.finder_open_and_wait(vnc, dump_dir, vol_name, alive=alive, timeout=15.0)
    uidump.finder_open_and_wait(
        vnc, dump_dir, "System Folder", parent_title=vol_name, alive=alive, timeout=15.0
    )
    uidump.finder_open_and_wait(
        vnc, dump_dir, "Control Panels", parent_title="System Folder", alive=alive, timeout=15.0
    )
    es_snap = uidump.finder_open_and_wait(
        vnc,
        dump_dir,
        "Energy Saver",
        parent_title="Control Panels",
        window_title="Energy Saver",
        alive=alive,
        timeout=20.0,
    )
    time.sleep(1.5)
    vnc.capture(str(work_dir / "energy-saver.png"))
    es_titles = [w.title for w in es_snap.windows]
    print(f"[PANELS] Energy Saver windows={es_titles}", flush=True)

    # Close Energy Saver (Control Panel quits on Cmd-W) and folders back to Desktop
    vnc.key("super-w")
    time.sleep(0.8)
    _close_finder_windows(vnc, dump_dir, timeout=30.0)

    print(f"[PANELS] Opening Apple System Profiler from {vol_name} -> System Folder -> Apple Menu Items...", flush=True)
    uidump.finder_open_and_wait(vnc, dump_dir, vol_name, alive=alive, timeout=15.0)
    uidump.finder_open_and_wait(
        vnc, dump_dir, "System Folder", parent_title=vol_name, alive=alive, timeout=15.0
    )
    uidump.finder_open_and_wait(
        vnc, dump_dir, "Apple Menu Items", parent_title="System Folder", alive=alive, timeout=15.0
    )
    # Type-select and open Apple System Profiler once; ASP performs a synchronous
    # hardware inventory scan on startup before entering WaitNextEvent, so uidump
    # requests can briefly time out until ASP's main window settles.
    finder.dispatch_open(
        None, "Apple System Profiler", parent_title="Apple Menu Items", vnc=vnc,
        dump_dir=dump_dir, alive=alive, key_delay=0.04, select_settle=0.5, clear=False,
    )
    asp_snap = None
    asp_started = time.monotonic()
    asp_dl = asp_started + 45.0
    while time.monotonic() < asp_dl:
        if not alive():
            raise RuntimeError("Emulator exited while waiting for Apple System Profiler")
        try:
            s = uidump.snapshot(dump_dir, timeout=5.0)
        except TimeoutError:
            time.sleep(0.5)
            continue
        if any("Apple System Profiler" in w.title and w.visible for w in s.windows):
            asp_snap = s
            break
        time.sleep(0.5)
    if asp_snap is None:
        raise AssertionError("Apple System Profiler window never appeared within 45s")
    print(f"[PANELS] ASP appeared in {time.monotonic() - asp_started:.1f}s", flush=True)
    # Give ASP time to complete its Hardware/Network/ATA/ATAPI overview scan cleanly,
    # ensure ASP itself is frontmost (not a periodic Control Strip Extension poll),
    # capture its verified screenshot, then quit before closing Finder windows.
    time.sleep(8.0)
    asp_quit_dl = time.monotonic() + 25.0
    asp_captured = False
    while time.monotonic() < asp_quit_dl:
        try:
            asp_snap = uidump.snapshot(dump_dir, timeout=15.0)
        except TimeoutError:
            time.sleep(0.5)
            continue
        uidump.sync_guest_geometry(vnc, asp_snap)
        proc_info = asp_snap.foreground_process
        front_name = (proc_info.name if proc_info is not None else asp_snap.raw.get("frontApp")) or ""
        asp_win = next((w for w in asp_snap.windows if "Apple System Profiler" in w.title and w.visible), None)
        if front_name == "Apple System Profiler" and asp_win is not None:
            if not asp_captured:
                vnc.capture(str(work_dir / "apple-system-profiler.png"))
                asp_texts = [
                    item.text for w in asp_snap.windows for item in getattr(w, "items", ()) if getattr(item, "text", None)
                ]
                print(
                    f"[PANELS] ASP front={front_name!r} "
                    f"windows={[w.title for w in asp_snap.windows]} items={len(asp_texts)}",
                    flush=True,
                )
                asp_captured = True
            vnc.key("super-q")
            time.sleep(1.0)
        elif asp_win is not None:
            sb = asp_win.struct_bounds
            vnc.click(sb.left + min(80, max(20, (sb.right - sb.left) // 2)), sb.top + 10, settle=0.4)
        elif asp_captured and front_name != "Apple System Profiler":
            break
        else:
            # Wait briefly across transient background polls (e.g. Control Strip Extension)
            # where ASP's window is omitted from that frame's foreground snapshot.
            time.sleep(0.4)
    assert asp_captured, "Apple System Profiler did not become frontmost before quit/capture"
    _close_finder_windows(vnc, dump_dir, timeout=30.0)


def _run_laptop(source_disk: Path, work_dir: Path, *, skip_apps: bool) -> None:
    print("=== PowerBook3,2 (laptop) Mac OS 9.2.2 E2E ===", flush=True)
    lat_dir = work_dir / "laptop"
    lat_dir.mkdir(parents=True, exist_ok=True)
    disk = lat_dir / "disk.dsk"
    session.clone_disk(source_disk, disk)
    su: dict = {}
    session.apply_su_schedule("off", source_disk, disk, su)

    feed = lat_dir / "battery.feed"
    _write_feed(
        feed, avail=1, present=1, ac=1, charging=1, percent=65,
        current_ma=800, voltage_mv=12200, time_min=45,
    )
    dump_dir = lat_dir / "uidump"
    dump_dir.mkdir()

    cmd = mark_test_boot([
        str(TOOLS_DIR / "sheep"), "boot",
        "--profile", "newworld-native-product-v0228",
        "--system", str(disk),
        "--timeout", "420",
        "--label", "powerbook-922-e2e",
        "--env", "NS_MACHINE_FORM_FACTOR=laptop",
        "--env", "NS_PMU_TRACE=1",
        "--env", "NS_UI_AUTH=1",
        "--env", f"NS_UI_DUMP_DIR={dump_dir}",
        "--env", f"NS_BATTERY_TEST_FEED={feed}",
    ])
    env = dict(os.environ)
    env["NS_SLOT_STREAM_BOOTLOG"] = "1"
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    proc = runner.Runner(cmd, env=env)
    proc.start()

    try:
        run_dir = _wait_for_run_dir(proc)
        port_text = newworld.pref_value(run_dir / "prefs", "vncport")
        port = int(port_text) if port_text and port_text.isdigit() else 5900

        _wait_for_ready_count(proc, 1, timeout=120.0)
        log1 = proc.log_text()
        assert "[MACHINE-FORM] form_factor=laptop model=PowerBook3,2 via=pmu" in log1, (
            "Missing PowerBook3,2 machine form receipt"
        )
        assert "[SYSV] osVersion=0x0922" in log1, "Expected Mac OS 9.2.2"
        for parcel in ("'via-pmu'/'rtc'", "'via-pmu-99'/'power-mgt'", "'backlight'/'backlight'"):
            assert parcel in log1, f"Missing ROM parcel extraction: {parcel}"
        _check_af0_clean(log1)

        vnc = session.open_console_for_log(run_dir / "boot.log", legacy_port=port)
        try:
            # 1. Initial 65% AC charging state
            sha1, w1 = _wait_strip_visible(vnc, lat_dir, timeout=20.0)
            print(f"[FEED 1: 65% AC] strip sha={sha1[:12]} width={w1}", flush=True)

            # 2. Switch to 25% discharging (no AC lightning bolt, ~2/8 bars)
            _write_feed(
                feed, avail=1, present=1, ac=0, charging=0, percent=25,
                current_ma=-1200, voltage_mv=11100, time_min=55,
            )
            sha2, w2 = _wait_strip_change(vnc, lat_dir, "s2-25pct", sha1, timeout=12.0)
            print(f"[FEED 2: 25% BAT] strip sha={sha2[:12]} width={w2}", flush=True)

            # 3. Low-battery 5% reserve test
            _write_feed(
                feed, avail=1, present=1, ac=0, charging=0, percent=5,
                current_ma=-2500, voltage_mv=10600, time_min=4,
            )
            time.sleep(5.0)
            dismissed = _dismiss_modal_if_present(vnc, dump_dir, lat_dir, "s3-low")
            sha3, w3 = _strip_sha_and_width(vnc, lat_dir / "s3-5pct.png", lat_dir / "s3-5pct")
            print(f"[FEED 3: 5% LOW] strip sha={sha3[:12]} width={w3} modal_dismissed={dismissed}", flush=True)

            # 4. Unavailable fallback (available=0) — must stay stable and crash-free
            _write_feed(
                feed, avail=0, present=0, ac=1, charging=0, percent=-1,
                current_ma=0, voltage_mv=0, time_min=-1,
            )
            time.sleep(4.0)
            _dismiss_modal_if_present(vnc, dump_dir, lat_dir, "s4-unavail")
            sha4, w4 = _strip_sha_and_width(vnc, lat_dir / "s4-unavail.png", lat_dir / "s4-unavail")
            _check_af0_clean(proc.log_text())
            print(f"[FEED 4: UNAVAIL] strip sha={sha4[:12]} width={w4}", flush=True)

            # Restore clean 65% AC before opening panels
            _write_feed(
                feed, avail=1, present=1, ac=1, charging=1, percent=65,
                current_ma=800, voltage_mv=12200, time_min=45,
            )
            time.sleep(2.5)

            vol_name = hilite.boot_volume_name(disk)
            if not skip_apps:
                _inspect_panels(vnc, proc, dump_dir, lat_dir, vol_name)

            # 5. Authentic same-PID Finder Special -> Restart
            restart_deadline = time.monotonic() + 90.0
            reset_acked = False
            while time.monotonic() < restart_deadline:
                _close_finder_windows(vnc, dump_dir, timeout=30.0)
                snap_r = uidump.snapshot(dump_dir, timeout=10.0)
                uidump.sync_guest_geometry(vnc, snap_r)
                front_r = snap_r.front_window()
                if snap_r.modal_active or (front_r is not None and front_r.is_dialog):
                    _dismiss_modal_if_present(vnc, dump_dir, lat_dir, "restart-modal")
                    continue
                if not hilite.finder_authenticated(snap_r):
                    vnc.click(580, 415, settle=0.4)
                    continue
                # usb_host_mouse_refresh_absolute damps corrections below ~9 px into a 0 px
                # deadband under Mac OS 9's ~4.24 units/px scaling: pre-park at y=0 with 2.0s
                # settle so a long desktop move (y~415 -> 0) lands squarely inside the 20 px
                # Special title (y=0..9), and aim at the lower half of Restart's 16 px cell
                # (y~125 in 113..128) after visual review so downward shortfall never drops
                # into Sleep (<=112).
                special_menu = snap_r.menu_bar.menu("Special")
                title_x = (
                    (special_menu.left + special_menu.title_right) // 2
                    if special_menu is not None and special_menu.title_right > special_menu.left
                    else 247
                )
                vnc.move(title_x, 0, settle=2.0)

                def _restart_row_lower(path: str, menu: uidump.Menu, item: uidump.MenuItem) -> tuple[int, int, int, int]:
                    left, _top, right, bottom = menus.locate_menu_item_bounds(path, menu, item)
                    return (left, bottom, right, bottom + 2)

                menus.select_menu(
                    None, "Special", "Restart", vnc=vnc, snapshot=snap_r,
                    allow_shortcut=False, settle=2.5, review=_restart_row_lower,
                )
                print("[RESTART] Issued Special -> Restart; awaiting PMU RESET...", flush=True)
                ack_dl = min(time.monotonic() + 25.0, restart_deadline)
                while time.monotonic() < ack_dl:
                    if "[PMU] authentic guest RESET acknowledged" in proc.log_text():
                        reset_acked = True
                        break
                    time.sleep(0.25)
                if reset_acked:
                    break
            assert reset_acked, "Special -> Restart did not trigger [PMU] authentic guest RESET acknowledged"
            print("[RESTART] Awaiting [READY] #2...", flush=True)
            _wait_for_ready_count(proc, 2, timeout=120.0)
            log2 = proc.log_text()
            assert "[PMU] authentic guest RESET acknowledged" in log2, (
                "Missing [PMU] authentic guest RESET acknowledgment"
            )
            _check_af0_clean(log2)
            print("[RESTART] Same-PID Restart reached [READY] #2 cleanly!", flush=True)

            # 6. Host SIGUSR1 clean shutdown on PowerBook3,2
            print("[SHUTDOWN] Sending SIGUSR1...", flush=True)
            proc.request_shutdown()
            rc = proc.wait(90.0)
            if rc != 0:
                # Fallback diagnostic note if SIGUSR1 timed out
                raise AssertionError(
                    f"SIGUSR1 shutdown returned rc={rc}; tail:\n"
                    + "\n".join(proc.log_text().splitlines()[-35:])
                )
        except Exception:
            try:
                vnc.capture(str(lat_dir / "fail-screen.png"))
            except Exception:
                pass
            raise
        finally:
            try:
                (lat_dir / "boot.log").write_text(proc.log_text(), encoding="utf-8")
            except Exception:
                pass
            vnc.close()

        full_log = proc.log_text()
        (lat_dir / "boot.log").write_text(full_log, encoding="utf-8")
        assert "[PMU] authentic guest POWERDOWN acknowledged" in full_log, (
            "Missing [PMU] authentic guest POWERDOWN receipt"
        )
        m = None
        for m in PMU_SUMMARY_RE.finditer(full_log):
            pass
        assert m is not None, "Missing [PMU] summary receipt"
        cmds, smart_batt, unknown = int(m.group(1)), int(m.group(2)), int(m.group(3))
        assert unknown == 0, f"Unexpected unknown PMU commands: {unknown}"
        assert smart_batt >= 2, f"Expected >= 2 smart_batt reads after restart, got {smart_batt}"
        assert len({sha1, sha2, sha3, sha4}) == 4, (
            f"Expected 4 distinct Control Strip renders across feed transitions, got "
            f"{[s[:10] for s in (sha1, sha2, sha3, sha4)]}"
        )
        _check_af0_clean(full_log)
        print(
            f"[LAPTOP PASS] cmds={cmds} smart_batt={smart_batt} unknown={unknown} "
            f"strips={[s[:8] for s in (sha1, sha2, sha3, sha4)]} exit=0",
            flush=True,
        )
    finally:
        if proc.wait(0.05) is None:
            proc.terminate()
        fast_path.receipts(proc.log_text(), runner="powerbook-battery-check-laptop")


def _run_desktop(source_disk: Path, work_dir: Path) -> None:
    print("=== PowerMac3,1 (desktop) Zero-Regression E2E ===", flush=True)
    desk_dir = work_dir / "desktop"
    desk_dir.mkdir(parents=True, exist_ok=True)
    disk = desk_dir / "disk.dsk"
    session.clone_disk(source_disk, disk)
    su: dict = {}
    session.apply_su_schedule("off", source_disk, disk, su)

    cmd = mark_test_boot([
        str(TOOLS_DIR / "sheep"), "boot",
        "--profile", "newworld-native-product-v0228",
        "--system", str(disk),
        "--timeout", "180",
        "--label", "desktop-922-parity",
        "--env", "NS_MACHINE_FORM_FACTOR=desktop",
        "--env", "NS_UI_AUTH=1",
    ])
    env = dict(os.environ)
    env["NS_SLOT_STREAM_BOOTLOG"] = "1"
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    proc = runner.Runner(cmd, env=env)
    proc.start()

    try:
        _wait_for_run_dir(proc)
        _wait_for_ready_count(proc, 1, timeout=120.0)
        log = proc.log_text()
        assert "[MACHINE-FORM] form_factor=desktop model=PowerMac3,1 via=cuda" in log, (
            "Expected PowerMac3,1 via-cuda machine form on desktop mode"
        )
        assert "[PMU]" not in log, "Desktop profile should not instantiate PMU"
        assert "[SYSV] osVersion=0x0922" in log
        _check_af0_clean(log)

        proc.request_shutdown()
        rc = proc.wait(90.0)
        assert rc == 0, f"Desktop SIGUSR1 shutdown exited with {rc}"
        full_log = proc.log_text()
        (desk_dir / "boot.log").write_text(full_log, encoding="utf-8")
        _check_af0_clean(full_log)
        print("[DESKTOP PASS] PowerMac3,1 via-cuda clean boot + SIGUSR1 shutdown exit=0", flush=True)
    finally:
        if proc.wait(0.05) is None:
            proc.terminate()
        fast_path.receipts(proc.log_text(), runner="powerbook-battery-check-desktop")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", help="Path to installed Mac OS 9.2.2 disk image")
    parser.add_argument("--mode", choices=("laptop", "desktop", "both"), default="both")
    parser.add_argument("--artifacts", help="Directory for test artifacts/screenshots")
    parser.add_argument("--keep-artifacts", action="store_true")
    parser.add_argument("--skip-apps", action="store_true",
                        help="Skip opening Energy Saver & Apple System Profiler")
    args = parser.parse_args(argv)

    try:
        source_disk = _resolve_disk(args.system)
    except FileNotFoundError as exc:
        print(f"POWERBOOK-E2E: UNMEASURED ({exc})", file=sys.stderr)
        return 4

    owned_tmp = args.artifacts is None
    work_dir = Path(args.artifacts) if args.artifacts else Path(tempfile.mkdtemp(prefix="ss-powerbook-e2e-"))
    work_dir.mkdir(parents=True, exist_ok=True)
    failed = False
    try:
        if args.mode in ("laptop", "both"):
            _run_laptop(source_disk, work_dir, skip_apps=args.skip_apps)
        if args.mode in ("desktop", "both"):
            _run_desktop(source_disk, work_dir)
        print(f"POWERBOOK-E2E: PASS (mode={args.mode}, artifacts={work_dir})", flush=True)
        return 0
    except Exception as exc:
        failed = True
        print(f"POWERBOOK-E2E: FAIL ({exc}) [artifacts kept at {work_dir}]", file=sys.stderr)
        return 1
    finally:
        if owned_tmp and not failed and not args.keep_artifacts:
            shutil.rmtree(work_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
