#!/usr/bin/env python3
"""Issue #10 Mac OS 9.2.2 (v02.28) PowerBook via-pmu & battery E2E gate.

Verifies the PowerBook3,2 laptop machine profile end-to-end on a private APFS
clone of an installed Mac OS 9.2.2 disk (by default [assets.disk-apps-922]):
  1. Device tree + ROM parcels: PowerBook3,2 / via-pmu / rtc / power-mgt / backlight.
  2. Live NS_BATTERY_TEST_FEED transitions across Control Strip Battery Monitor:
     - 65% AC charging -> 25% unplugged discharging -> 5% low-battery -> available=0.
     - Confirms PMU_SMART_BATTERY_STATE (0x6f) re-reads, visual Control Strip hash
       changes, and clean $AF0 state throughout.
  3. Energy Saver Control Panel & Apple System Profiler inspection via UIDump and the native console.
  4. Authentic same-PID Finder Special -> Restart ([PMU] authentic guest RESET).
  5. Host SIGUSR1 graceful shutdown -> clean exit 0 ([PMU] authentic guest POWERDOWN).
  6. Optional Desktop (PowerMac3,1 / via-cuda) parity & zero-regression boot/shutdown.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import signal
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
    driver,
    fast_path,
    finder,
    hilite,
    menus,
    newworld,
    runner,
    session,
    shared_driver,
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


def _reset_cursor(log: str, since: int) -> int | None:
    # Same-PID restarts share a log and a lease. Neither a previous RESET
    # nor READY between dispatch and RESET authenticates the new desktop.
    marker = "[PMU] authentic guest RESET acknowledged"
    pos = log.find(marker, since)
    return None if pos < 0 else pos + len(marker)


def _wait_for_ready_count(proc: runner.Runner, count: int, timeout: float = 120.0,
                          *, since: int = 0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        hits = proc.log_text().count("[READY] desktop settled", since)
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


def _owned_window(snap: uidump.Snapshot, app: str, title: str, ptr: str | None = None) -> bool:
    owner = snap.foreground_process
    front = snap.front_window()
    if (owner is None or not owner.named(app) or snap.modal_active is not False
            or not front or front.index != snap.front_index or not front.visible
            or not front.active or front.collapsed or front.suspect
            or not front._d.get("ptr") or (ptr and front._d["ptr"] != ptr)):
        return False
    if app == "Finder":
        return uidump.qualified_finder_owner(snap) and finder.front_window_matches(snap, title=title)
    # A modeless control panel may itself be a DialogRecord. Only its own
    # named, active window can be closed. An alert must not receive Cmd-W.
    if app == "Energy Saver":
        return front.title == title
    return (snap.front_window_is_dialog_record is False and not front.is_dialog
            and front.title.startswith(title))


def _capture_panel(ui, name: str, path: Path, *, timeout: float, key: str) -> None:
    def owned(snap):
        return _owned_window(snap, name, name)

    first = ui.wait_for(owned, step=f"{name} foreground", timeout=timeout)
    if name == "Apple System Profiler":
        # The window precedes the synchronous hardware scan. Preserve its
        # observation interval and recheck focus after the capture.
        time.sleep(8.0)
        first = ui.wait_for(owned, step="Profiler after hardware scan", timeout=20.0)
    ui.vnc.capture(str(path))
    ptr = first.front_window()._d["ptr"]
    confirmed = ui.wait_for(
        lambda snap: _owned_window(snap, name, name, ptr)
        and snap.foreground_process.psn == first.foreground_process.psn
        and snap.nonce != first.nonce and snap.raw["ticks"] >= first.raw["ticks"],
        step=f"{name} before close", timeout=20.0)
    print(f"[PANELS] {name} windows={[w.title for w in confirmed.windows]}", flush=True)
    ui.key(key)


def _inspect_panels(ui, work_dir: Path, vol_name: str) -> None:
    print(f"[PANELS] Opening Energy Saver from volume {vol_name!r}...", flush=True)
    panels = finder.open_path(ui, (vol_name, "System Folder", "Control Panels"),
                              timeout=25.0, reissue=0)
    ptr = panels.front_window()._d["ptr"]
    finder.dispatch_open(ui, "Energy Saver", parent_title="Control Panels",
                         parent_ptr=ptr, select_settle=uidump.FINDER_SELECT_SETTLE)
    _capture_panel(ui, "Energy Saver", work_dir / "energy-saver.png", timeout=25.0, key="super-w")

    # The existing System Folder is the parent for both paths. Returning to
    # the desktop and retyping the volume has opened Trash and then Web.
    ui.wait_for(lambda snap: _owned_window(snap, "Finder", "Control Panels", ptr),
                step="Energy Saver returned to Control Panels", timeout=25.0)
    ui.key("super-w")
    ui.wait_for(lambda snap: _owned_window(snap, "Finder", "System Folder"),
                step="Control Panels closed to System Folder", timeout=20.0)
    print("[PANELS] Opening Apple System Profiler via Apple Menu Items...", flush=True)
    items = finder.open_folder(ui, "Apple Menu Items", parent_title="System Folder",
                               timeout=25.0, reissue=0)
    finder.dispatch_open(ui, "Apple System Profiler", parent_title="Apple Menu Items",
                         parent_ptr=items.front_window()._d["ptr"], key_delay=0.06,
                         select_settle=uidump.FINDER_SELECT_SETTLE)
    _capture_panel(ui, "Apple System Profiler", work_dir / "apple-system-profiler.png",
                   timeout=45.0, key="super-q")


def _boot_guard(proc: runner.Runner, env: dict, start: int, label: str) -> session.LifecycleLeaseGuard:
    binary = Path(env.get("NS_SLOT_BINARY") or session.EMULATOR).expanduser().resolve()
    identity = session.wait_for_lifecycle_lease(
        proc._proc, invocation_start=start, expected_binary=binary,
        expected_label=label, timeout=45.0)
    return session.LifecycleLeaseGuard(identity, proc._proc.pid, start, binary, label)


def _shutdown(guard: session.LifecycleLeaseGuard) -> None:
    # Runner owns the launcher. Only the leased emulator handles the power key.
    guard.action(lambda: os.kill(guard.identity.emulator_pid, signal.SIGUSR1), allow_clean_exit=True)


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
        "--env", "NS_UI_FOREGROUND_SNAPSHOT=1",
        "--env", f"NS_BATTERY_TEST_FEED={feed}",
    ])
    env = dict(os.environ)
    env["NS_SLOT_STREAM_BOOTLOG"] = "1"
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    proc = runner.Runner(cmd, env=env)
    start = int(time.time())
    proc.start()

    try:
        guard = _boot_guard(proc, env, start, "powerbook-922-e2e")
        identity = guard.identity
        run_dir = identity.run_dir
        guard.verify()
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

        guard.verify()
        vnc = session.LeaseBoundClient(guard, session.open_console_for_log(
            run_dir / "boot.log", legacy_port=port, expected_peer_pid=identity.emulator_pid))
        try:
            ui = driver.UiDriver(
                session=guard, vnc=vnc, dump_dir=dump_dir, artifacts_dir=lat_dir,
                snapshot_transport=session.FilePollSnapshotTransport(dump_dir, qualified=True),
                log_fn=proc.log_text, alive=proc.is_running)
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
                _inspect_panels(ui, lat_dir, vol_name)

            # 5. Authentic same-PID Finder Special -> Restart
            restart_deadline = time.monotonic() + 90.0
            reset_at = None
            while time.monotonic() < restart_deadline:
                # Profiler can leave Finder busy through several snapshot
                # requests. Await each close within the existing restart
                # deadline without sending another key into an unknown window.
                finder.close_to_desktop(ui, step_timeout=25.0,
                                        timeout=min(60.0, restart_deadline - time.monotonic()))
                snap_r = ui.wait_for(
                    lambda snap: uidump.qualified_finder_owner(snap)
                    and hilite.finder_authenticated(snap) and finder.is_desktop_front(snap),
                    step="Finder Special menu", timeout=10.0)
                # Input scaling can leave a short move several pixels shy.
                # Confirm the guest cursor reached the title before pressing.
                special_menu = snap_r.menu_bar.menu("Special")
                bounds = snap_r.menu_bar.title_bounds_for(special_menu) if special_menu else None
                if bounds is None:
                    raise RuntimeError("Missing live Special title bounds")
                point = vnc.wait_pointer_converged(*bounds.center, tolerance=8, timeout=8.0)
                print(f"[RESTART] title={bounds.center} cursor={point}", flush=True)

                def _restart_row_lower(path: str, menu: uidump.Menu, item: uidump.MenuItem) -> tuple[int, int, int, int]:
                    # Review the held menu again if the first frame preceded
                    # drawing. Do not replay a mouse-down or guess a row.
                    for attempt in range(3):
                        try:
                            left, _top, right, bottom = menus.locate_menu_item_bounds(path, menu, item)
                            if time.monotonic() >= restart_deadline:
                                raise TimeoutError("Restart review expired")
                            return (left, bottom - 6, right, bottom)
                        except menus.MenuReviewError:
                            print(f"[RESTART] held cursor={vnc.cursor_point()}", flush=True)
                            (lat_dir / f"restart-menu-{attempt}.png").write_bytes(Path(path).read_bytes())
                            if attempt == 2 or time.monotonic() >= restart_deadline:
                                raise
                            vnc.capture(path)

                dispatch_at = len(proc.log_text())
                menus.select_menu(
                    None, "Special", "Restart", vnc=vnc, snapshot=snap_r,
                    allow_shortcut=False, settle=2.5, review=_restart_row_lower,
                )
                print("[RESTART] Issued Special -> Restart; awaiting PMU RESET...", flush=True)
                ack_dl = min(time.monotonic() + 25.0, restart_deadline)
                while time.monotonic() < ack_dl:
                    reset_at = _reset_cursor(proc.log_text(), dispatch_at)
                    if reset_at is not None:
                        break
                    time.sleep(0.25)
                if reset_at is not None:
                    break
            assert reset_at is not None, "Special -> Restart did not trigger [PMU] authentic guest RESET acknowledged"
            print("[RESTART] Awaiting [READY] #2...", flush=True)
            _wait_for_ready_count(proc, 1, timeout=120.0, since=reset_at)
            log2 = proc.log_text()
            assert "[PMU] authentic guest RESET acknowledged" in log2, (
                "Missing [PMU] authentic guest RESET acknowledgment"
            )
            _check_af0_clean(log2)
            print("[RESTART] Same-PID Restart reached [READY] #2 cleanly!", flush=True)

            # 6. Host SIGUSR1 clean shutdown on PowerBook3,2
            print("[SHUTDOWN] Sending SIGUSR1...", flush=True)
            _shutdown(guard)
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
    start = int(time.time())
    proc.start()

    try:
        guard = _boot_guard(proc, env, start, "desktop-922-parity")
        _wait_for_ready_count(proc, 1, timeout=120.0)
        log = proc.log_text()
        assert "[MACHINE-FORM] form_factor=desktop model=PowerMac3,1 via=cuda" in log, (
            "Expected PowerMac3,1 via-cuda machine form on desktop mode"
        )
        assert "[PMU]" not in log, "Desktop profile should not instantiate PMU"
        assert "[SYSV] osVersion=0x0922" in log
        _check_af0_clean(log)

        _shutdown(guard)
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
    except shared_driver.SharedDriverError as exc:
        failed = True
        print(f"POWERBOOK-E2E: UNMEASURED ({exc})", file=sys.stderr)
        return 4
    except Exception as exc:
        failed = True
        print(f"POWERBOOK-E2E: FAIL ({exc}) [artifacts kept at {work_dir}]", file=sys.stderr)
        return 1
    finally:
        if owned_tmp and not failed and not args.keep_artifacts:
            shutil.rmtree(work_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
