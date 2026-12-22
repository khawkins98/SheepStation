#!/usr/bin/env python3
"""NewWorld #447 integration gate: repeated same-PID guest Restart and scheduler reset."""
from __future__ import annotations

import argparse
import os
import sys
import tempfile
import time
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE.parent / "tools"))

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, finder, menus, newworld, runner, session, uidump
from sse2e.vnc import Vnc
import restart_contract


def _lease_emu_pid(run_dir: Path) -> int | None:
    lease_path = run_dir.parent.parent / "lease"
    if not lease_path.is_file():
        return None
    fields: dict[str, str] = {}
    for raw in lease_path.read_text(errors="replace").splitlines():
        if "=" in raw:
            k, v = raw.split("=", 1)
            fields[k.strip()] = v.strip()
    if fields.get("rundir") != str(run_dir):
        return None
    pid_text = fields.get("emu_pid", "")
    return int(pid_text) if pid_text.isdigit() else None


def _wait_for_run_dir(proc: runner.Runner, timeout: float = 20.0) -> Path | None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for line in proc.log_text().splitlines():
            boot_log = newworld.launch_log_from_line(line)
            if boot_log is not None:
                return boot_log.parent
        if proc.wait(0.1) is not None:
            return None
        time.sleep(0.1)
    return None


def _finder_restart(vnc: Vnc, dump_dir: Path, *, confirm=None,
                    timeout: float = 90.0, settle: float = 12.0,
                    acknowledge_alert=None, review_menu: bool = False) -> None:
    """Drive Finder's real Special -> Restart command over VNC/ADB.

    With `confirm`, the selection CONVERGES instead of being fired once and hoped for. The menu
    drag is an ordinary guest input event and guest input events get dropped -- the same way
    Cmd-Q does -- and a dropped drag is indistinguishable from a slow guest until the caller's
    whole restart budget expires. One shared-folder run selected Restart, saw nothing happen,
    and waited 120s for a `restarted` event the guest was never going to send; the guest log for
    that window shows Finder simply sitting at its `Unix` window the entire time.

    `confirm` returns True once the restart is genuinely under way (the caller owns that
    evidence -- a Cuda RESET line, a supervisor event). Re-issuing is safe precisely because it
    is gated on that: a selection that DID land is confirmed and never repeated.

    Without `confirm` the behaviour is unchanged -- one selection, no waiting -- so the existing
    same-PID gate keeps its own ack loop and failure semantics.
    """
    deadline = time.monotonic() + 30.0
    last_error: Exception | None = None
    snap = None
    restart = None
    while time.monotonic() < deadline:
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError as exc:
            last_error = exc
            time.sleep(0.3)
            continue
        if time.monotonic() >= deadline:
            continue
        if acknowledge_alert is not None and acknowledge_alert(snap):
            time.sleep(0.13)
            continue
        try:
            restart = uidump.find_menu_item(snap, "Restart", menu="Special")
        except AssertionError as exc:
            # Finder can transiently publish only its zero-sized utility windows while changing
            # front applications. An empty menu inventory is not authority to guess coordinates;
            # wait for a later semantic snapshot within the same bounded deadline.
            last_error = exc
            time.sleep(0.3)
            continue
        break
    else:
        raise TimeoutError(f"Finder Restart menu remained unavailable after READY: {last_error}")
    assert snap is not None and restart is not None
    if not restart.enabled:
        raise AssertionError("Finder Special -> Restart is disabled")
    screen = snap.raw.get("screen") or {}
    width = int(screen.get("width", 0))
    height = int(screen.get("height", 0))
    if width < 300 or height < 140:
        raise AssertionError(f"restart gate cannot reach the measured Finder menu geometry: {screen}")

    # UIDUMP measures guest pixels, whereas VNC injects canvas pixels. A fresh
    # keyboard-only journey has never declared this scale; without it, a 640x480
    # guest in an 800x600 canvas receives x=184 for the intended Special x=230.
    uidump.sync_guest_geometry(vnc, snap)

    # Finder's menu bar is anchored at the upper-left independently of display size: Special is
    # at x=230 and Restart's live row center is y=120 on the verified 9.2.2 menu inventory above.
    # First require those coordinates to be on this measured screen, then use a held-button drag,
    # matching a human Finder menu selection rather than the host Power-key/SIGHUP shortcut.
    def requalify(remaining):
        # A PowerBook's Control Strip can briefly own a snapshot between Finder turns.
        # Re-read ownership on that turn only, and still require Finder before sending input.
        deadline = time.monotonic() + min(remaining, 10.0)
        while (budget := deadline - time.monotonic()) > 0:
            fresh = uidump.snapshot(dump_dir, timeout=min(3.0, budget))
            if time.monotonic() >= deadline:
                break
            if (finder.is_control_strip_owner(fresh) or
                    (acknowledge_alert is not None and acknowledge_alert(fresh))):
                time.sleep(min(0.13, max(0.0, deadline - time.monotonic())))
                continue
            owner = fresh.foreground_process
            if (owner is None or not owner.named("Finder") or
                    owner.type_hex != finder.FINDER_TYPE_HEX or owner.signature_hex != finder.FINDER_SIG_HEX or
                    fresh.modal_active or fresh.front_window_is_dialog_record or
                    not uidump.find_menu_item(fresh, "Restart", menu="Special").enabled):
                raise AssertionError(f"Finder Restart refused: foreground authority changed\n{fresh.render()}")
            if time.monotonic() < deadline:
                uidump.sync_guest_geometry(vnc, fresh)
                return fresh
        raise TimeoutError("Finder Restart could not requalify foreground Finder")

    def select_reviewed_restart(fresh):
        # The PowerBook menu includes Sleep. Find the visible Restart row on the
        # opened menu rather than trusting the desktop's measured row coordinate.
        driver = SimpleNamespace(artifacts_dir=dump_dir / "restart-menu", vnc=vnc)
        menus.select_menu(driver, "Special", "Restart", snapshot=fresh,
                          allow_shortcut=False)

    _finder_restart_select(vnc, confirm=confirm, timeout=timeout, settle=settle,
                           authorize=requalify if review_menu or uidump._foreground_requests.get() else None,
                           select=select_reviewed_restart if review_menu else None)


def _finder_restart_select(vnc, *, confirm=None, timeout: float = 90.0,
                           settle: float = 12.0, authorize=None, select=None) -> None:
    """Issue the Special -> Restart drag, converging on `confirm` when one is given.

    Split from the semantic lookup above so the convergence is testable without a live guest.
    """
    if select is None:
        def select(_snap):
            vnc.menu_select(230, 270, 120)

    if confirm is None:
        select(authorize(timeout) if authorize is not None else None)
        return

    attempts = 0
    last_review_error = None
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        snap = None
        if authorize is not None:
            if confirm():
                return
            snap = authorize(max(0.0, deadline - time.monotonic()))
            if confirm():
                return
            if time.monotonic() >= deadline:
                break
        try:
            select(snap)
        except menus.MenuReviewError as exc:
            # The held-menu helper releases the mouse without selecting a row.
            last_review_error = exc
            continue
        attempts += 1
        # Each selection gets its OWN settle window rather than one shared budget: that is what
        # makes "nothing happened" recoverable instead of merely slow.
        settle_until = min(time.monotonic() + settle, deadline)
        while time.monotonic() < settle_until:
            if confirm():
                # Say when a retry was load-bearing. Without this, "the first selection landed"
                # and "the guest dropped one and the retry saved the run" look identical in a
                # passing log, and those are different facts about how flaky this transport is.
                if attempts > 1:
                    print(f"Finder Restart took effect on selection {attempts}", flush=True)
                return
            time.sleep(0.05)
    raise TimeoutError(
        f"Finder Special -> Restart never took effect after {attempts} selection(s) in "
        f"{timeout:.0f}s; the guest never began restarting"
        + (f". Last menu review: {last_review_error}" if last_review_error else "")
    )


def run_restart_gate(cycles: int = 2, timeout: float = 240.0, profile: str = "newworld-e2e") -> int:
    """Run an authentic same-PID multi-cycle restart integration gate."""
    print(f"=== NewWorld Same-PID Restart Gate (cycles={cycles}) ===", flush=True)
    dump_dir = Path(tempfile.mkdtemp(prefix="ss-restart-ui-"))
    
    # The profile resolver owns media and binary preflight.  Do not duplicate
    # the asset registry with a machine-specific path here.
    binary = (REPO / "SheepShaver/src/Unix/SheepShaver").resolve()
    if not binary.exists():
        print(f"RESTART-GATE: FAIL: SheepShaver binary not found at {binary}")
        return 1

    slot_cmd = [
        str(REPO / "SheepShaver/tools/sheep"),
        "boot",
        "--profile", profile,
        "--timeout", str(int(timeout)),
        "--env", f"NS_UI_DUMP_DIR={dump_dir}",
    ]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        slot_cmd += ["--env", f"{k}={v}"]
    
    print("Launching SheepShaver slot boot (same-PID restart)...", flush=True)
    env = dict(os.environ)
    env["NS_SLOT_STREAM_BOOTLOG"] = "1"
    proc = runner.Runner(mark_test_boot(slot_cmd), env=env)
    proc.start()
    vnc: Vnc | None = None

    run_dir = _wait_for_run_dir(proc)
    if run_dir is None:
        print("RESTART-GATE: FAIL: slot wrapper did not publish a boot log")
        proc.terminate()
        return 1
    port_text = newworld.pref_value(run_dir / "prefs", "vncport")
    port = int(port_text) if port_text and port_text.isdigit() else 0
    if port <= 0:
        print(f"RESTART-GATE: FAIL: invalid VNC port in {run_dir / 'prefs'}")
        proc.terminate()
        return 1
    
    # Step 2: Loop for N restart cycles
    try:
        for cycle in range(1, cycles + 1):
            print(f"\n--- Cycle {cycle}/{cycles}: Waiting for [READY] ---")
            deadline = time.monotonic() + 90.0
            ready = False
            while time.monotonic() < deadline:
                text = proc.log_text()
                if text.count("[READY]") >= cycle:
                    print(f"Cycle {cycle}: Reached [READY] desktop settled")
                    ready = True
                    break
                if proc.wait(0.1) is not None:
                    print(f"RESTART-GATE: FAIL: emulator exited prematurely during cycle {cycle}")
                    return 1
                time.sleep(0.5)

            if not ready:
                print(f"RESTART-GATE: FAIL: timed out waiting for [READY] on cycle {cycle}")
                proc.terminate()
                return 1

            # Give Finder 2 seconds to settle
            time.sleep(2.0)

            # Trigger Restart for this cycle
            if vnc is None:
                vnc = session.open_console_for_log(
                    run_dir / "boot.log",
                    expected_peer_pid=_lease_emu_pid(run_dir),
                    legacy_port=port,
                    vnc_factory=Vnc,
                    wait_for_vnc=False,
                )
            print(f"Cycle {cycle}: Selecting Finder Special -> Restart over VNC...")
            _finder_restart(vnc, dump_dir)

            # Wait for reset acknowledgement
            ack_deadline = time.monotonic() + 30.0
            acked = False
            while time.monotonic() < ack_deadline:
                text = proc.log_text()
                reset_acks = (
                    text.count("[CUDA] authentic guest RESET acknowledged")
                    + text.count("[PMU] authentic guest RESET acknowledged")
                )
                if reset_acks >= cycle:
                    print(f"Cycle {cycle}: Verified authentic guest RESET acknowledged")
                    acked = True
                    break
                if proc.wait(0.1) is not None:
                    print(f"RESTART-GATE: FAIL: emulator exited during reset cycle {cycle}")
                    return 1
                time.sleep(0.5)

            if not acked:
                print(f"RESTART-GATE: FAIL: RESET not acknowledged for cycle {cycle}")
                proc.terminate()
                return 1

        # Step 3: Wait for final post-restart [READY]
        final_cycle = cycles + 1
        print(f"\n--- Post-Restart Final Cycle: Waiting for [READY] #{final_cycle} ---")
        deadline = time.monotonic() + 90.0
        ready = False
        while time.monotonic() < deadline:
            text = proc.log_text()
            if text.count("[READY]") >= final_cycle:
                print(f"Post-restart: Reached final [READY] desktop settled")
                ready = True
                break
            if proc.wait(0.1) is not None:
                print("RESTART-GATE: FAIL: emulator exited before final READY")
                return 1
            time.sleep(0.5)

        if not ready:
            print("RESTART-GATE: FAIL: timed out waiting for final [READY]")
            proc.terminate()
            return 1

        time.sleep(2.0)

        # Step 4: Issue final clean shutdown (SIGUSR1)
        print("\n--- Final Step: Issuing SIGUSR1 (host shutdown request) ---")
        proc.request_shutdown()

        exit_code = proc.wait(60.0)
        if exit_code != 0:
            print(f"RESTART-GATE: FAIL: process exit code {exit_code} (expected 0)")
            return 1

        # Step 5: Validate restart log contract using restart_contract
        log_text = proc.log_text()
        error = restart_contract.restart_cycle_contract_error(log_text, cycles=cycles)
        if error:
            print(f"RESTART-GATE: FAIL: {error}")
            return 1

        print("=== RESTART-GATE: PASS (All same-PID cycles verified) ===")
        return 0

    finally:
        if vnc is not None:
            vnc.close()
        proc.terminate()
        boot_log = run_dir / "boot.log"
        log_text = (boot_log.read_text(errors="replace")
                    if boot_log.is_file() else proc.log_text())
        fast_path.receipts(log_text, runner="newworld-restart")


def main() -> int:
    parser = argparse.ArgumentParser(description="NewWorld same-PID restart gate validator")
    parser.add_argument("--cycles", type=int, default=2, help="Number of restart cycles to execute")
    parser.add_argument("--timeout", type=float, default=240.0, help="Total run timeout")
    parser.add_argument("--profile", default="newworld-e2e", help="Sheep boot profile (default: newworld-e2e)")
    args = parser.parse_args()
    return run_restart_gate(cycles=args.cycles, timeout=args.timeout, profile=args.profile)


if __name__ == "__main__":
    sys.exit(main())
