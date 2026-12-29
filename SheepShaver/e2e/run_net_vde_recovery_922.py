#!/usr/bin/env python3
"""Live Mac OS 9.2.2 v02.28 private-VDE networking contracts (issue #205).

Two modes over an isolated private vde_switch (zero internet, private APFS clone,
shared /tmp/ns-boot-flock lease, NS_RTC_EPOCH=3879103029):

  1. --mode tcp-recovery:
     Compares synchronous and asynchronous Open Transport TCP echo before and
     after killing and replacing the private vde_switch WITHOUT rebooting the
     guest. Requires exact nonces, single completion per request, guest notifier
     entry/return balance, VDE-NET reconnect witness, zero Cuda RESET, active
     OF_ETHER_GMAC driver, clean Shut Down, clean DSErr, and live JIT fastpath.

  2. --mode multicast-restart:
     Traces Ethernet multicast join, active reception, leave, and post-leave
     suppression (verified by a unicast liveness fence) across one authentic
     Special -> Restart (same emulator PID, Cuda RESET) with active multicast
     bursts during restart, confirming zero stale callbacks, active OF_ETHER_GMAC
     driver (zero HLE ether.cpp/DLPI calls), clean post-restart delivery,
     balanced VDE teardown, clean Shut Down, clean DSErr, and live JIT fastpath.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack, contextmanager
import ctypes
import ctypes.util
from dataclasses import asdict
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import time

from run_ati_pixel_witness import build_testout_disk, read_testout_journal
from sse2e import drive, failure_bundle, fast_path, finder as finder_ui, guards, hilite, journey, native_nvram, newworld, observe, session, shutdown_wait, waits
from sse2e.driver import UiDriver

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"
PEER = session.TOOLS_DIR / "ether-ndrv" / "vde_ip_peer.py"
DEFAULT_PROBE = Path(__file__).resolve().parents[1] / "build" / "guest-ot-net-probe" / "OtNetRecoveryProbe.bin"
APP_NAME = "OtNetRecoveryProbe"
RESET = session.RESET_ACK_MARKER
POWERDOWN = session.POWERDOWN_ACK_MARKER


class Unavailable(RuntimeError):
    """Prerequisites or instruments could not be admitted."""


class CustodyError(RuntimeError):
    """Run evidence could not be bound to this invocation."""


def prerequisites(system: Path | None, probe: Path) -> str:
    if system is None or not system.is_file():
        raise Unavailable("supply an owned installed Mac OS 9.2.2 image with --system")
    if not probe.is_file():
        raise Unavailable(f"missing {APP_NAME} binary ({probe})")
    switch = shutil.which("vde_switch")
    if switch is None:
        raise Unavailable("vde_switch is absent")
    library = ctypes.util.find_library("vdeplug")
    if not library:
        raise Unavailable("libvdeplug is absent")
    try:
        ctypes.CDLL(library)
    except OSError as exc:
        raise Unavailable(f"libvdeplug could not load: {exc}") from exc
    try:
        session.resolve_sheep_asset("rom-newworld-922")
    except RuntimeError as exc:
        raise Unavailable(f"required v02.28 ROM unavailable: {exc}") from exc
    return switch


def wait_for(predicate, seconds: float, reason: str, *, error=RuntimeError):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.20)
    raise error(reason)


@contextmanager
def child(command: list[str], log: Path):
    with log.open("ab") as output:
        proc = subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
        )
        try:
            yield proc
        finally:
            stop_proc(proc)


def stop_proc(proc: subprocess.Popen | None) -> None:
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def build_testout_with_plan(work: Path, probe: Path, plan_text: str) -> Path:
    """Build TestOut HFS image containing OtNetRecoveryProbe and :PlanData."""
    wrapped = build_testout_disk(work, probe, app_name=APP_NAME)
    bare = work / "testout.hfs"
    plan_file = work / "PlanData"
    plan_file.write_text(plan_text, encoding="ascii")
    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    for cmd in (
        ["hmount", str(bare)],
        ["hcopy", "-t", str(plan_file), ":PlanData"],
        ["humount"],
    ):
        cp = subprocess.run(cmd, env=env, text=True, capture_output=True)
        if cp.returncode != 0:
            raise RuntimeError(f"{cmd[0]} failed: {cp.stdout}{cp.stderr}")
    if wrapped.exists():
        wrapped.unlink()
    wrap = subprocess.run(
        [str(session.TOOLS_DIR / "sheep"), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    return wrapped


def _parse_kv_line(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def verify_active_driver_gmac(log: str) -> dict:
    """Identify the active Ethernet driver on 9.2.2 v02.28 and exclude HLE ether.cpp."""
    if "[GMAC] registered:" not in log or "host-bridge=attached (backend in [GMAC-NET])" not in log:
        raise RuntimeError("active OF_ETHER_GMAC driver registration missing from boot.log")
    if "[ETHER-NDRV]" in log:
        raise RuntimeError("unexpected [ETHER-NDRV] HLE/trial driver activity on GMAC arm")
    if "[ETHER-DLPI]" in log:
        raise RuntimeError("unexpected [ETHER-DLPI] ether.cpp HLE call on GMAC arm")
    if "[PK-DT] ethernet node" in log:
        raise RuntimeError("unexpected New Classic [PK-DT] ethernet node on NewWorld 9.2.2")
    gmac_net = re.findall(
        r"^\[GMAC-NET\] backend=vde attached=1 tx=\{offered=(\d+) sent=(\d+).*? "
        r"rx=\{host=(\d+) delivered=(\d+)",
        log, re.M,
    )
    if not gmac_net or not any(int(s) > 0 and int(d) > 0 for _, s, _, d in gmac_net):
        raise RuntimeError("GMAC/VDE host bridge lacked nonzero tx sent and rx delivered counters")
    return {
        "driver": "OF_ETHER_GMAC (Apple ROM gmac lanLib + dev_gmac)",
        "hle_ether_dlpi_calls": 0,
        "gmac_net_samples": len(gmac_net),
    }


def score_tcp_recovery_journal(
    journal: str,
    nonces: dict[str, str],
    pre_peer_events: list[dict],
    post_peer_events: list[dict],
    boot_log: str,
) -> dict:
    """Validate sync vs async TCP echo before and after VDE link loss without rebooting."""
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    if any(ln.startswith("FAIL ") or ln.startswith("ERROR ") for ln in lines):
        raise RuntimeError(f"guest journal reported failure: {[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}")
    if "SUMMARY mode=tcp-recovery passed=4 failed=0" not in lines:
        raise RuntimeError("guest journal lacked SUMMARY mode=tcp-recovery passed=4 failed=0")

    legs: dict[str, dict[str, str]] = {}
    for tag in ("PRE_SYNC", "PRE_ASYNC", "POST_SYNC", "POST_ASYNC"):
        matches = [ln for ln in lines if ln.startswith(f"PASS {tag} ")]
        if len(matches) != 1:
            raise RuntimeError(f"expected exactly 1 PASS line for {tag}, got {len(matches)}")
        kv = _parse_kv_line(matches[0])
        want_mode = "sync" if tag.endswith("_SYNC") else "async"
        if kv.get("mode") != want_mode:
            raise RuntimeError(f"{tag} wrong mode: {kv.get('mode')!r} != {want_mode!r}")
        if kv.get("nonce") != nonces[tag]:
            raise RuntimeError(f"{tag} nonce mismatch: {kv.get('nonce')!r} != {nonces[tag]!r}")
        if kv.get("completions") != "1":
            raise RuntimeError(f"{tag} expected single completion=1, got {kv.get('completions')!r}")
        if want_mode == "async":
            entries = int(kv.get("notifier_entries", "0"))
            returns = int(kv.get("notifier_returns", "0"))
            conns = int(kv.get("connect_events", "0"))
            datas = int(kv.get("data_events", "0"))
            if entries <= 0 or entries != returns:
                raise RuntimeError(f"{tag} invalid notifier balance entries={entries} returns={returns}")
            if conns != 1 or datas <= 0:
                raise RuntimeError(f"{tag} missing async connect/data events conn={conns} data={datas}")
        legs[tag] = kv

    # Verify independent peer receipts for both pre-loss and post-loss switch epochs.
    for phase_name, events, want_tags in (
        ("pre-loss", pre_peer_events, ("PRE_SYNC", "PRE_ASYNC")),
        ("post-loss", post_peer_events, ("POST_SYNC", "POST_ASYNC")),
    ):
        echoes = [ev for ev in events if ev.get("event") == "tcp-echo"]
        if len(echoes) != 2:
            raise CustodyError(f"{phase_name} peer recorded {len(echoes)} TCP echoes, expected 2")
        for tag in want_tags:
            prefix = "SYNC" if tag.endswith("_SYNC") else "ASYNC"
            want_payload = f"{prefix}:{tag}:{nonces[tag]}"
            matched = [ev for ev in echoes if ev.get("payload") == want_payload]
            if len(matched) != 1 or matched[0].get("completions") != 1:
                raise CustodyError(f"{phase_name} peer lacked exact single echo for {tag}")

    # Verify host VDE link-loss recovery WITHOUT guest reboot.
    if RESET in boot_log:
        raise RuntimeError("unexpected Cuda RESET during no-reboot TCP link-loss recovery")
    if not re.search(r"^VDE-NET state=connected recovered_after_attempt=\d+$", boot_log, re.M):
        raise RuntimeError("boot.log lacked VDE-NET state=connected recovered_after_attempt= witness")
    stopped = re.findall(r"^VDE-NET state=stopped opens=(\d+) closes=(\d+) live=0$", boot_log, re.M)
    if not any(int(o) >= 2 and o == c for o, c in stopped):
        raise RuntimeError(f"boot.log lacked balanced post-recovery VDE teardown (opens>=2, opens==closes): {stopped}")

    driver_info = verify_active_driver_gmac(boot_log)
    return {
        "legs": legs,
        "driver": driver_info,
        "vde_reconnected": True,
        "reboot_count": 0,
    }


def score_multicast_restart_journals(
    g0_journal: str,
    g1_journal: str,
    nonces: dict[str, str],
    g0_peer_events: list[dict],
    g1_peer_events: list[dict],
    boot_log: str,
    restart_offset: int,
) -> dict:
    """Validate multicast join/leave/traffic across Special -> Restart."""
    parsed = {}
    for gen, text, peer_events in ((0, g0_journal, g0_peer_events), (1, g1_journal, g1_peer_events)):
        lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
        if any(ln.startswith("FAIL ") or ln.startswith("ERROR ") for ln in lines):
            raise RuntimeError(f"gen {gen} journal failed: {[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}")
        if f"SUMMARY mode=multicast-restart gen={gen} passed=2 failed=0" not in lines:
            raise RuntimeError(f"gen {gen} lacked SUMMARY passed=2 failed=0")
        join_lines = [ln for ln in lines if ln.startswith(f"PASS MCAST_JOIN gen={gen} ")]
        leave_lines = [ln for ln in lines if ln.startswith(f"PASS MCAST_LEAVE gen={gen} ")]
        if len(join_lines) != 1 or len(leave_lines) != 1:
            raise RuntimeError(f"gen {gen} missing exact MCAST_JOIN/MCAST_LEAVE PASS rows")
        jkv = _parse_kv_line(join_lines[0])
        lkv = _parse_kv_line(leave_lines[0])
        if jkv.get("nonce") != nonces[f"g{gen}_join"] or int(jkv.get("join_rx", "0")) < 1:
            raise RuntimeError(f"gen {gen} MCAST_JOIN nonce/count mismatch: {jkv}")
        if int(jkv.get("stale_rx", "1")) != 0:
            raise RuntimeError(f"gen {gen} received stale multicast frames on join: {jkv}")
        if lkv.get("fence") != nonces[f"g{gen}_fence"] or int(lkv.get("fence_rx", "0")) != 1:
            raise RuntimeError(f"gen {gen} MCAST_LEAVE unicast liveness fence missing: {lkv}")
        if int(lkv.get("left_rx", "1")) != 0 or int(lkv.get("stale_rx", "1")) != 0:
            raise RuntimeError(f"gen {gen} received post-leave or stale multicast frames: {lkv}")
        if not any(ev.get("event") == "mcast-join-served" and ev.get("nonce") == nonces[f"g{gen}_join"] for ev in peer_events):
            raise CustodyError(f"gen {gen} peer lacked matching mcast-join-served receipt")
        if not any(ev.get("event") == "mcast-leave-served" and ev.get("nonce_fence") == nonces[f"g{gen}_fence"] for ev in peer_events):
            raise CustodyError(f"gen {gen} peer lacked matching mcast-leave-served receipt")
        parsed[f"gen{gen}"] = {"join": jkv, "leave": lkv}

    if RESET not in boot_log[:restart_offset]:
        raise RuntimeError("authentic Cuda RESET missing before restart_offset")
    later = boot_log[restart_offset:]
    if POWERDOWN not in later:
        raise RuntimeError("authentic Cuda POWERDOWN missing after restart")
    stopped = re.findall(r"^VDE-NET state=stopped opens=(\d+) closes=(\d+) live=0$", later, re.M)
    if not any(int(o) >= 2 and o == c for o, c in stopped):
        raise RuntimeError(f"unbalanced VDE teardown across restart: {stopped}")
    if "[GMAC-FRAME]" in boot_log and "dst=mcast" not in boot_log:
        raise RuntimeError("GMAC frame log recorded zero multicast frames")
    driver_info = verify_active_driver_gmac(boot_log)
    return {
        "generations": parsed,
        "driver": driver_info,
        "restart_reset_observed": True,
        "stale_callbacks": 0,
    }


def _read_jsonl(path: Path) -> list[dict]:
    if not path.is_file():
        return []
    rows = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.strip()
        if line:
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return rows


def _launch_probe_from_finder(guest, console, artifacts: Path, step_label: str) -> None:
    waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step=f"{step_label}: authenticated Finder ready",
        timeout=90,
        snapshot_timeout=15.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    driver = UiDriver(
        session=guest,
        console=console,
        snapshot_transport=guest.snapshot_transport,
        dump_dir=guest.dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
    )
    time.sleep(waits.DEFAULT_RESTORE_SETTLE_S)
    finder_ui.close_to_desktop(driver, timeout=90, step_timeout=35.0, snapshot_timeout=15.0)
    finder_ui.open_path(
        driver, ("TestOut",), close_to_desktop_first=False, focus_desktop=True,
        timeout=90, snapshot_timeout=15.0, settle_restore=None,
    )
    # Under contention even the two ordinary lease-guarded focus samples
    # exhausted 10 s. Allow one 20 s dispatch inside the existing peer
    # deadline, without retrying input or extending the network witness.
    finder_ui.dispatch_open(driver, APP_NAME, selection_name="OtNet", parent_title="TestOut",
                            timeout=20, key_delay=0.07)
    # Sample for unexpected alerts while the peer independently observes
    # network traffic. Do not treat a still-visible Finder as launch success.
    time.sleep(2.5)
    try:
        snap = guest.snapshot(timeout=5.0)
        if snap.modal_active:
            (artifacts / f"{step_label}-modal.json").write_text(json.dumps(snap.raw, indent=2))
            console.capture(str(artifacts / f"{step_label}-modal.png"))
            raise RuntimeError(f"{step_label}: unexpected modal after launching {APP_NAME}")
    except TimeoutError:
        pass


def _await_return_to_finder(guest, console, artifacts: Path, timeout: float = 95.0):
    driver = UiDriver(
        session=guest,
        console=console,
        snapshot_transport=guest.snapshot_transport,
        dump_dir=guest.dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
    )
    return driver.wait_for(
        finder_ui.is_finder_owner,
        timeout=timeout,
        snapshot_timeout=15.0,
        step="probe returned to Finder",
    )


def _binary_build_id(binary_path: Path, launch_path: Path) -> str:
    if launch_path.is_file():
        kv = newworld.key_value_file(launch_path)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(session.TOOLS_DIR / "core" / "build-identity"), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    return proc.stdout.strip().split()[0]


def _shutdown_from_finder(guest, console) -> tuple[str, dict]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated, step="authenticated Finder before Shut Down",
        timeout=60, snapshot_timeout=15.0, lease=runner, alive=runner.is_running, capture_bundle_on_failure=False,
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


def _restart_from_finder(guest, console, ready_timeout: int = 480):
    snap = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated, step="authenticated Finder before Restart",
        timeout=60, snapshot_timeout=15.0, lease=guest.runner, alive=guest.runner.is_running, capture_bundle_on_failure=False,
    )
    hilite.finder_shutdown_select(
        console,
        item_y=hilite.special_item_y(snap, ("Restart",)),
        confirm=lambda: RESET in guest.current_log_slice(),
        timeout=30,
    )
    return guest.await_same_pid_restart(ready_timeout=ready_timeout)


def run(args: argparse.Namespace, switch_bin: str) -> int:
    root = args.artifact_dir.resolve()
    try:
        root.mkdir(mode=0o700, parents=True)
    except FileExistsError:
        print(f"E2E-NET-VDE-RECOVERY-922: FATAL-HARNESS artifact dir exists ({root})")
        return 4

    source = args.system.resolve(strict=True)
    probe = args.probe.resolve(strict=True)
    result: dict = {
        "verdict": "UNMEASURED",
        "mode": args.mode,
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source": str(source),
        "probe": str(probe),
        "probe_sha256": session.file_sha256(probe),
    }

    try:
        with ExitStack() as stack:
            medium = session.clone_disk(source, root / "system.dsk").resolve()
            session.apply_su_schedule("off", source, medium, result)
            binary_sha = session.file_sha256(session.EMULATOR)
            result["binary_sha256"] = binary_sha
            libs = subprocess.check_output(["otool", "-L", str(session.EMULATOR)], text=True)
            if "libvdeplug" not in libs:
                raise Unavailable("SheepShaver built without libvdeplug")

            nonces: dict[str, str] = {}
            if args.mode == "tcp-recovery":
                for tag in ("PRE_SYNC", "PRE_ASYNC", "POST_SYNC", "POST_ASYNC"):
                    nonces[tag] = secrets.token_hex(12)
                plan_text = (
                    "mode=tcp-recovery\n"
                    "peer_ip=10.99.0.1\n"
                    "port_pre=7777\n"
                    "port_post=7778\n"
                    f"nonce_pre_sync={nonces['PRE_SYNC']}\n"
                    f"nonce_pre_async={nonces['PRE_ASYNC']}\n"
                    f"nonce_post_sync={nonces['POST_SYNC']}\n"
                    f"nonce_post_async={nonces['POST_ASYNC']}\n"
                )
            else:
                for key in ("g0_join", "g0_left", "g0_fence", "g0_stale",
                            "g1_join", "g1_left", "g1_fence", "g1_stale"):
                    nonces[key] = secrets.token_hex(12)
                plan_text = (
                    "mode=multicast-restart\n"
                    "peer_ip=10.99.0.1\n"
                    "udp_port=7779\n"
                    "mcast_port=7780\n"
                    "g0_group=224.0.1.77\n"
                    "g1_group=224.0.1.78\n"
                    f"g0_nonce_join={nonces['g0_join']}\n"
                    f"g0_nonce_left={nonces['g0_left']}\n"
                    f"g0_nonce_fence={nonces['g0_fence']}\n"
                    f"g0_nonce_stale={nonces['g0_stale']}\n"
                    f"g1_nonce_join={nonces['g1_join']}\n"
                    f"g1_nonce_left={nonces['g1_left']}\n"
                    f"g1_nonce_fence={nonces['g1_fence']}\n"
                    f"g1_nonce_stale={nonces['g1_stale']}\n"
                )

            exchange = build_testout_with_plan(root, probe, plan_text)
            private = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="ss-vde205-", dir="/tmp")))
            endpoint = private / "switch"
            control = endpoint / "ctl"

            switch_proc: subprocess.Popen | None = None

            def start_switch(log_name: str) -> subprocess.Popen:
                p = subprocess.Popen(
                    [switch_bin, "--sock", str(endpoint), "--nostdin", "--rcfile", "/dev/null",
                     "--mode", "0600", "--dirmode", "0700"],
                    stdin=subprocess.DEVNULL,
                    stdout=(root / log_name).open("ab"),
                    stderr=subprocess.STDOUT,
                )
                wait_for(control.is_socket, 5.0, "private vde_switch did not publish ctl socket", error=Unavailable)
                return p

            switch_proc = start_switch("switch-1.log")
            stack.callback(lambda: stop_proc(switch_proc))

            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"i205-{args.mode}-{secrets.token_hex(6)}"
                return runner

            guest = session.GuestSession(
                medium,
                root / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_UI_AUTH": "1",
                    "NS_INPUT_LOCKOUT": "1",
                    "NS_2853_ETHER_NDRV": "0",
                    "NS_ETHER_DLPI_TRACE": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
                },
                foreground_qualified=True,
                native=native_nvram.launch_inputs("off"),
                timeout=args.boot_timeout or (1200 if args.mode == "multicast-restart" else 600),
                emulator_args=("--ether", f"vde:{endpoint}", "--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            try:
                guest.start()
            except (session.BootAdmissionError, session.LifecycleLeaseNotPublished) as exc:
                raise Unavailable(f"no owned guest slot admitted: {exc}") from exc

            result["lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            result["provenance"] = provenance

            try:
                if not drive._await_ready(guest.runner, args.ready_timeout):
                    raise RuntimeError("initial Finder READY missing")
                console = guest.attach_console()

                if args.mode == "tcp-recovery":
                    pre_log = root / "peer-pre.jsonl"
                    with child(
                        [sys.executable, str(PEER), str(endpoint), "--label", "i205-pre",
                         "--tcp-port", "7777", "--expect-echoes", "2", "--timeout", "100"],
                        pre_log,
                    ) as pre_peer:
                        wait_for(
                            lambda: any(r.get("event") == "peer-attached" for r in _read_jsonl(pre_log)),
                            6.0, "pre-loss VDE peer did not attach", error=Unavailable,
                        )
                        _launch_probe_from_finder(guest, console, root, "tcp-recovery")
                        rc_pre = pre_peer.wait(timeout=90)
                        if rc_pre != 0:
                            raise RuntimeError(f"pre-loss TCP peer failed (exit={rc_pre})")

                    # Authentic host VDE link loss WITHOUT rebooting the guest:
                    # kill ONLY our private switch PID, pause, start a brand-new switch.
                    stop_proc(switch_proc)
                    switch_proc = None
                    time.sleep(1.2)
                    switch_proc = start_switch("switch-2.log")
                    wait_for(
                        lambda: bool(re.search(
                            r"^VDE-NET state=connected recovered_after_attempt=\d+$",
                            guest.log_text(), re.M,
                        )),
                        30.0, "VDE backend did not reconnect after switch replacement",
                    )

                    post_log = root / "peer-post.jsonl"
                    with child(
                        [sys.executable, str(PEER), str(endpoint), "--label", "i205-post",
                         "--tcp-port", "7778", "--expect-echoes", "2", "--timeout", "100"],
                        post_log,
                    ) as post_peer:
                        wait_for(
                            lambda: any(r.get("event") == "peer-attached" for r in _read_jsonl(post_log)),
                            6.0, "post-loss VDE peer did not attach", error=Unavailable,
                        )
                        rc_post = post_peer.wait(timeout=90)
                        if rc_post != 0:
                            raise RuntimeError(f"post-loss TCP peer failed (exit={rc_post})")

                    snap_done = _await_return_to_finder(guest, console, root, timeout=60.0)
                    final_log, shutdown_info = _shutdown_from_finder(guest, console)
                    dserr_v = failure_bundle.analyze_dserr(final_log, snapshot=snap_done)
                    if dserr_v.status != "clean":
                        raise RuntimeError(f"guest DSErr not clean: {dserr_v.codes}")
                    journal = read_testout_journal(exchange, root, journal_name="ot_net_recovery.txt")
                    (root / "ot_net_recovery.txt").write_text(journal, encoding="utf-8")
                    result["contract"] = score_tcp_recovery_journal(
                        journal, nonces, _read_jsonl(pre_log), _read_jsonl(post_log), final_log,
                    )
                    result["dserr"] = asdict(dserr_v)
                    result["shutdown"] = shutdown_info
                else:
                    g0_log = root / "peer-g0.jsonl"
                    with child(
                        [sys.executable, str(PEER), str(endpoint), "--label", "i205-mcast-g0",
                         "--no-tcp", "--expect-mcast-leave", "--timeout", "180"],
                        g0_log,
                    ) as g0_peer:
                        wait_for(
                            lambda: any(r.get("event") == "peer-attached" for r in _read_jsonl(g0_log)),
                            6.0, "gen-0 multicast peer did not attach", error=Unavailable,
                        )
                        _launch_probe_from_finder(guest, console, root, "mcast-gen0")
                        rc0 = g0_peer.wait(timeout=150)
                        if rc0 != 0:
                            raise RuntimeError(f"gen-0 multicast peer failed (exit={rc0})")
                    _await_return_to_finder(guest, console, root, timeout=45.0)

                    # Authentic Special -> Restart with active stale multicast bursts
                    # aimed at Gen 0's group during the restart boundary.
                    burst_log = root / "peer-restart-burst.jsonl"
                    restarted = None
                    with child(
                        [sys.executable, str(PEER), str(endpoint), "--label", "i205-mcast-burst",
                         "--no-tcp", "--burst-mcast", f"224.0.1.77:{nonces['g0_left']}"],
                        burst_log,
                    ) as burst_peer:
                        restarted = _restart_from_finder(guest, console, ready_timeout=args.ready_timeout)
                        burst_peer.wait(timeout=15)
                    console = guest.attach_console()
                    result["restart"] = asdict(restarted)

                    g1_log = root / "peer-g1.jsonl"
                    with child(
                        [sys.executable, str(PEER), str(endpoint), "--label", "i205-mcast-g1",
                         "--no-tcp", "--expect-mcast-leave", "--timeout", "180"],
                        g1_log,
                    ) as g1_peer:
                        wait_for(
                            lambda: any(r.get("event") == "peer-attached" for r in _read_jsonl(g1_log)),
                            6.0, "gen-1 multicast peer did not attach", error=Unavailable,
                        )
                        _launch_probe_from_finder(guest, console, root, "mcast-gen1")
                        rc1 = g1_peer.wait(timeout=150)
                        if rc1 != 0:
                            raise RuntimeError(f"gen-1 multicast peer failed (exit={rc1})")
                    snap_done = _await_return_to_finder(guest, console, root, timeout=45.0)
                    final_log, shutdown_info = _shutdown_from_finder(guest, console)
                    dserr_v = failure_bundle.analyze_dserr(final_log, snapshot=snap_done)
                    if dserr_v.status != "clean":
                        raise RuntimeError(f"guest DSErr not clean: {dserr_v.codes}")
                    g0_journal = read_testout_journal(exchange, root, journal_name="ot_net_mcast_g0.txt")
                    g1_journal = read_testout_journal(exchange, root, journal_name="ot_net_mcast_g1.txt")
                    (root / "ot_net_mcast_g0.txt").write_text(g0_journal, encoding="utf-8")
                    (root / "ot_net_mcast_g1.txt").write_text(g1_journal, encoding="utf-8")
                    result["contract"] = score_multicast_restart_journals(
                        g0_journal, g1_journal, nonces,
                        _read_jsonl(g0_log), _read_jsonl(g1_log),
                        final_log, restarted.end_offset,
                    )
                    result["dserr"] = asdict(dserr_v)
                    result["shutdown"] = shutdown_info

                guest.runner.copy_artifacts(root)
                result["binary_build_id"] = _binary_build_id(session.EMULATOR, root / "launch")
                result["bootLogReceipts"] = fast_path.receipts(
                    final_log, runner=f"net-vde-{args.mode}-922", best_effort_warning=True,
                )
                result["verdict"] = "PASS"
                (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
            except Exception:
                try:
                    guest.runner.copy_artifacts(root)
                except (OSError, session.LifecycleLeaseError) as exc:
                    result["artifact_refusal"] = str(exc)
                raise
    except (session.LifecycleLeaseError, CustodyError) as exc:
        result.update(verdict="FATAL-HARNESS", reason=str(exc))
    except (Unavailable, FileNotFoundError, native_nvram.Unavailable, session.CloneRefused) as exc:
        result.update(verdict="UNMEASURED", reason=str(exc))
    except Exception as exc:
        result.update(verdict="FAIL", reason=f"{type(exc).__name__}: {exc}")
    finally:
        drive.reactor_shutdown()
        if result["verdict"] != "PASS":
            (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")

    print(f"E2E-NET-VDE-RECOVERY-922 ({args.mode}): {result['verdict']} {result.get('reason', '')} ({root})", flush=True)
    return {"PASS": 0, "FAIL": 1, "UNMEASURED": 3, "FATAL-HARNESS": 4}[result["verdict"]]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("tcp-recovery", "multicast-restart"), required=True)
    parser.add_argument("--system", type=Path, required=True)
    parser.add_argument("--probe", type=Path, default=DEFAULT_PROBE)
    parser.add_argument("--ready-timeout", type=int, default=480)
    parser.add_argument("--boot-timeout", type=int, default=0)
    parser.add_argument(
        "--artifact-dir",
        type=Path,
        default=session.E2E_DIR / "artifacts" / f"net-vde-recovery-{time.strftime('%Y%m%d-%H%M%S')}-{secrets.token_hex(4)}",
    )
    args = parser.parse_args(argv)
    try:
        switch_bin = prerequisites(args.system, args.probe)
    except Unavailable as exc:
        print(f"E2E-NET-VDE-RECOVERY-922 ({args.mode}): UNMEASURED {exc}")
        return 3
    return run(args, switch_bin)


if __name__ == "__main__":
    raise SystemExit(main())
