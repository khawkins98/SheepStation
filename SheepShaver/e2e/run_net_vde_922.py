#!/usr/bin/env python3
"""Exercise private VDE AppleTalk Echo across one authentic 9.2.2 Restart."""

from __future__ import annotations

import argparse
from contextlib import contextmanager, ExitStack
import ctypes
import ctypes.util
from dataclasses import asdict
import hashlib
import json
from pathlib import Path
import re
import runpy
import secrets
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

from run_newworld_virtual_memory import parse_file_mapping_terminal
from sse2e import drive, failure_bundle, fast_path, hilite, journey, native_nvram, session
from sse2e import finder as finder_ui
from sse2e import shutdown_wait, uidump, vm_policy, waits

PROFILE = "newworld-native-product-v0228"
PEER = session.TOOLS_DIR / "ether-ndrv" / "aep_peer.py"
echo_matches = runpy.run_path(str(PEER))["echo_matches"]
LENGTHS = (40, 56)
GMAC_FRAME_CAP = re.compile(r"^\[GMAC-FRAME\] (rx|tx) n=64 [^\n]* \[cap reached\]$", re.M)
GMAC_DIRECTIONS = {"rx", "tx"}
UNWIND = session.CUDA_UNWIND_MARKER
RESET = session.RESET_ACK_MARKER
POWERDOWN = session.POWERDOWN_ACK_MARKER


class Unavailable(RuntimeError):
    """The specified arm or its instruments could not be admitted."""


class CustodyError(RuntimeError):
    """The run and its evidence could not be joined."""


def prerequisites(system):
    if system is None or not system.is_file():
        raise Unavailable("supply an owned installed Mac OS 9.2.2 image with SYSTEM")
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


def wait_for(predicate, seconds, reason, *, error=RuntimeError):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.20)
    raise error(reason)


@contextmanager
def child(command, log):
    with log.open("xb") as output:
        proc = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=output,
                                stderr=subprocess.STDOUT)
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


def switch_identity(proc, control):
    if proc.poll() is not None or not control.is_socket():
        raise CustodyError("owned VDE switch or its control socket disappeared")
    current = control.stat()
    return proc.pid, current.st_dev, current.st_ino


def check_switch(proc, control, expected):
    if switch_identity(proc, control) != expected:
        raise CustodyError("owned VDE switch control socket was replaced")


def read_events(path, *, live=False):
    lines = path.read_text().splitlines(keepends=True)
    return [json.loads(line) for line in lines if line.endswith("\n") or not live]


def check_peer(events, label, endpoint):
    attach = [row for row in events if row["event"] == "peer-attached"]
    if len(attach) != 1 or attach[0]["label"] != label or attach[0]["socket"] != str(endpoint):
        raise CustodyError("peer did not attach once to the owned switch under this epoch label")


def score_echo(events, nonce, label, endpoint):
    check_peer(events, label, endpoint)
    if events[0]["event"] != "peer-attached":
        raise CustodyError("peer events preceded switch attachment")
    reply = events[-1]
    if reply.get("event") != "AEP-PASS" or reply.get("nonce") != nonce.hex():
        raise CustodyError("peer exit lacked this epoch's Echo receipt")
    target = reply["target"]
    if (len(target) != 2 or not 1 <= target[0] <= 65534 or not 1 <= target[1] <= 253):
        raise CustodyError("peer receipt provided an invalid guest AppleTalk address")
    request = next((row for row in reversed(events[:-1])
                    if row["event"] == "AEP-request" and row["target"] == target), None)
    if (request is None or not echo_matches(bytes.fromhex(request["frame"]), target, nonce, reply=False)
            or not echo_matches(bytes.fromhex(reply["frame"]), target, nonce, reply=True)):
        raise CustodyError("peer receipt lacks the complete matching request and reply frames")
    return {"target": target, "nonce": nonce.hex(), "request": request["frame"], "reply": reply["frame"]}


def gmac_witnesses(log, wire_size):
    # Printed once per observed frame. A long request avoids minimum Ethernet padding.
    # GMAC may include an FCS in its descriptor; VDE sees the frame without it.
    frames = re.findall(
        r"^\[GMAC-FRAME\] (rx|tx) n=\d+ t=[\d.]+ len=(\d+) dst=ucast ddp type=4"
        r"(?: \[cap reached\])?$", log, re.M,
    )
    return {direction for direction, size in frames
            if int(size) == wire_size or (direction == "tx" and int(size) == wire_size + 4)}


def gmac_counters(log):
    counters = re.findall(
        r"^\[GMAC-NET\] backend=vde attached=1 tx=\{offered=\d+ sent=(\d+).*? "
        r"rx=\{host=\d+ delivered=(\d+)", log, re.M,
    )
    return [(int(sent), int(delivered)) for sent, delivered in counters]


def gmac_path(log, wire_size):
    return (gmac_witnesses(log, wire_size) == GMAC_DIRECTIONS
            and any(sent > 0 and delivered > 0 for sent, delivered in gmac_counters(log)))


def await_gmac_path(read_log, before, wire_size, epoch, *, timeout=35):
    reason = f"generation {epoch} lacked a fresh GMAC/VDE DDP path witness"
    try:
        wait_for(lambda: gmac_path(read_log()[before:], wire_size), timeout, reason,
                 error=TimeoutError)
    except TimeoutError as exc:
        log = read_log()
        window = log[before:]
        if gmac_path(window, wire_size):
            return
        # The producer's per-direction limits apply to the whole process.
        # A cap can hide a later witness in that direction only.
        missing = GMAC_DIRECTIONS - gmac_witnesses(window, wire_size)
        capped = set(GMAC_FRAME_CAP.findall(log))
        counters = gmac_counters(window)
        active = {direction for field, direction in enumerate(("tx", "rx"))
                  if any(row[field] > 0 for row in counters)}
        exhausted = missing & capped
        if missing & (active - capped) or not exhausted:
            raise RuntimeError(reason) from exc
        raise Unavailable(f"{reason}: GMAC frame observation exhausted for "
                          f"{', '.join(sorted(exhausted))}") from exc


def bind_launch(guest, binary_sha, endpoint, medium):
    try:
        binary, provenance, launch = journey.validate_provenance(guest)
    except RuntimeError as exc:
        raise CustodyError(f"slot launch provenance refused: {exc}") from exc
    expected_args = ["--ether", f"vde:{endpoint}", "--fastappletalk", "false", "--noclipboard", "true"]
    launch_env = dict(item.split("=", 1) for item in launch["env"].split() if "=" in item)
    with binary.open("rb") as stream:
        md5 = hashlib.file_digest(stream, "md5").hexdigest()
    if (provenance["binary_sha256"] != binary_sha
            or launch["binary_md5"] != md5
            or launch["label"] != guest.lease_identity.label
            or launch["profile"] != PROFILE or launch["test_boot"] != "1"
            or shlex.split(launch["args"]) != expected_args
            or launch_env.get("NS_NW_GMAC") != "1"
            or launch_env.get("NS_2853_ETHER_NDRV") != "0"
            or Path(launch_env.get("NS_M18_ATA_IMAGE", "")).resolve() != medium):
        raise CustodyError("launch did not bind the exact default-GMAC binary, private disk and switch arm")
    return provenance, launch


def snapshot(guest, predicate, step, timeout=30):
    return waits.wait_for_snapshot(
        guest.snapshot, predicate, step=step, timeout=timeout, lease=guest.runner,
        alive=guest.runner.is_running, capture_bundle_on_failure=False,
    )


def dserr(text, snap):
    verdict = failure_bundle.analyze_dserr(text, snapshot=snap)
    raw = snap.raw.get("dserrCode", {})
    if verdict.status == "error":
        raise RuntimeError(f"guest DSErr {verdict.codes}")
    if raw.get("status") != "readable" or raw.get("valueHex") != "0000":
        raise Unavailable("fresh authenticated AF0 sample did not read settled 0000")
    return asdict(verdict)


def finder(guest):
    return snapshot(guest, hilite.finder_authenticated, "authenticated Finder")


def panel_open(guest, console, volume, artifacts, *, shadow=None):
    # The Apple menu's dynamically populated Control Panels submenu does not
    # appear in the authenticated menu inventory. Open the actual control panel
    # from its Finder folder, qualifying each parent window.
    current = finder(guest).front_window()
    if current.title != "Control Panels" or not current.active or not current.visible or current.suspect:
        # Keep host guards on the current generation. The prior generation's
        # expected AppleTalk DialogRecord appears as modal in its [APP] log.
        context = dict(vnc=console, session=guest.runner, snapshot_fn=guest.snapshot,
                       artifacts_dir=artifacts, alive=guest.runner.is_running,
                       log_fn=guest.current_log_slice)
        finder_ui.close_to_desktop(guest, timeout=30, **context)
        for name, parent in ((volume, "Desktop"), ("System Folder", volume),
                             ("Control Panels", "System Folder")):
            finder_ui.open_item(guest, name, parent_title=parent, timeout=20, shadow=shadow if parent != "Desktop" else None,
                                **context)
    # AppleTalk is a modeless DialogRecord. The generic document waiter rejects
    # dialog records, so authenticate the exact panel and its Connect via control.
    finder_ui.dispatch_open(
        guest, "AppleTalk", vnc=console, parent_title="Control Panels", shadow=shadow,
        select_settle=uidump.FINDER_SELECT_SETTLE, log_fn=guest.current_log_slice,
        alive=guest.runner.is_running,
    )
    return snapshot(
        guest, lambda s: s.raw.get("frontApp") == "AppleTalk" and not s.modal_active
        and (w := s.front_window()) and w.title == "AppleTalk" and w.active
        and w.visible and not w.suspect and any(item.text == "Connect via:" for item in w.items),
        "authenticated AppleTalk control panel",
    )


def check_vm(guest):
    log = guest.current_log_slice()
    evidence = parse_file_mapping_terminal(log, expected_generation=guest.epoch)
    if evidence["status"] != "PASS":
        return None
    if evidence["fields"]["vm_oserr"] != 0:
        raise Unavailable("guest VM Gestalt failed")
    state = vm_policy.read(log)
    if state.state != "guest-controlled" or state.declined or not evidence["fields"]["vm_present"]:
        raise Unavailable(f"guest {guest.epoch} did not run the VM-on arm")
    return {"boot": state.to_dict(), "gestalt": evidence, "effective": "on"}


def echo_leg(guest, console, private_switch, control, identity, root, result, volume, *, finder_shadow=False):
    epoch = guest.epoch
    endpoint = control.parent
    label = f"{guest.lease_identity.label}-g{epoch}"
    nonce = secrets.token_bytes(LENGTHS[epoch])
    leg = root / f"gen{epoch}"
    leg.mkdir(mode=0o700)
    events = leg / "peer.jsonl"
    before = len(guest.log_text())
    result["generations"].append(receipt := {"epoch": epoch, "label": label,
                                          "lease": guest.lease_identity.to_dict(),
                                          "nonce": nonce.hex()})
    receipt["vm"] = wait_for(lambda: check_vm(guest), 18, "guest VM Gestalt unmeasured", error=Unavailable)
    receipt["dserr_finder"] = dserr(guest.current_log_slice(), finder(guest))
    check_switch(private_switch, control, identity)
    with child([sys.executable, str(PEER), str(endpoint), str(leg), "--timeout", "110",
                "--challenge", nonce.hex(), "--label", label], events) as peer:
        def attached():
            if peer.poll() is not None:
                raise Unavailable("VDE peer exited before attaching")
            return any(row["event"] == "peer-attached" for row in read_events(events, live=True))

        wait_for(attached, 6, "VDE peer did not attach", error=Unavailable)
        check_peer(read_events(events, live=True), label, endpoint)
        from sse2e.finder_shadow import FinderShadow
        panel = panel_open(guest, console, volume, leg,
                           shadow=FinderShadow(guest, vm_terminal=parse_file_mapping_terminal)
                           if finder_shadow else None)
        receipt["dserr_panel"] = dserr(guest.current_log_slice(), panel)
        (leg / "panel.json").write_text(json.dumps(panel.raw, indent=2))
        console.capture(str(leg / "panel.png"))
        rc = peer.wait(timeout=60)
        guest.verify()
        check_switch(private_switch, control, identity)
        if rc == 4:
            raise RuntimeError("attached VDE peer obtained no matching guest AppleTalk Echo")
        if rc:
            raise Unavailable(f"VDE peer failed (exit {rc})")
        if (leg / "challenge").read_text() != nonce.hex():
            raise CustodyError("peer challenge file changed")
        receipt["echo"] = score_echo(read_events(events), nonce, label, endpoint)
    await_gmac_path(guest.log_text, before, 36 + len(nonce), epoch)
    receipt["gmac_path"] = True
    console.key("super-w")


def restart_from_finder(guest, console):
    snap = finder(guest)
    hilite.finder_shutdown_select(
        console, item_y=hilite.special_item_y(snap, ("Restart",)),
        confirm=lambda: RESET in guest.current_log_slice(),
        timeout=30,
    )
    return guest.await_same_pid_restart(ready_timeout=125)


def shutdown_from_finder(guest, console):
    runner = guest.runner
    snap = finder(guest)
    y = hilite.special_item_y(snap, ("Shut Down", "Shut Down "))
    tail = shutdown_wait.LogTail(guest.boot_log)
    try:
        console.menu_select(230, 270, y)
    except session.LifecycleLeaseExited:
        # The lease-bound VNC release can race successful guest power-down.
        # The slot EXIT, completed lease and guest ack below own the verdict.
        pass
    progress = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(runner.proc), read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(60),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"guest Shut Down did not exit cleanly (exit={exit_code})")
    final = runner.read_scored_boot_log()
    return final, {"exit_code": exit_code, "wait": progress.to_dict(), "slot_outcome": runner.slot_outcome()}


def write_result(path, result):
    path.write_text(json.dumps(result, indent=2, default=str) + "\n")


def run(args, switch):
    root = args.artifact_dir.resolve()
    try:
        root.mkdir(mode=0o700, parents=True)
    except FileExistsError:
        print(f"E2E-NET-VDE-922: FATAL-HARNESS artifact directory already exists ({root})")
        return 4
    source = args.system.resolve(strict=True)
    result = {"verdict": "UNMEASURED", "profile": PROFILE, "source": str(source), "generations": [],
              "claim_class": "functional / load-recorded / timing-unqualified"}
    guest = None
    try:
        with ExitStack() as stack:
            source_stat = source.stat()
            result["source_sha256"] = session.file_sha256(source)
            medium = session.clone_disk(source, root / "system.dsk").resolve()
            if source_stat.st_ino == medium.stat().st_ino and source_stat.st_dev == medium.stat().st_dev:
                raise CustodyError("guest disk aliases its source")
            try:
                volume = hilite.boot_volume_name(medium)
            except RuntimeError as exc:
                raise Unavailable(f"installed 9.2.2 volume unavailable: {exc}") from exc
            result["volume"] = volume
            session.apply_su_schedule("off", source, medium, result)
            binary_sha = session.file_sha256(session.EMULATOR)
            libs = subprocess.check_output(["otool", "-L", str(session.EMULATOR)], text=True)
            if "libvdeplug" not in libs:
                raise Unavailable("SheepShaver built without libvdeplug")
            private = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="ss-vde-", dir="/tmp")))
            endpoint = private / "switch"
            control = endpoint / "ctl"
            # /dev/null as the rc file excludes user/site configuration and any extra ports.
            switch_proc = stack.enter_context(child(
                [switch, "--sock", str(endpoint), "--nostdin", "--rcfile", "/dev/null",
                 "--mode", "0600", "--dirmode", "0700"], root / "switch.log"))
            wait_for(control.is_socket, 5, "private switch did not publish its socket", error=Unavailable)
            identity = switch_identity(switch_proc, control)
            result["switch"] = {"socket": str(control), "pid_device_inode": identity}
            load = str(root / "load.log")
            load_tool = str(session.TOOLS_DIR / "diagnostics" / "ns-loadgate.sh")
            subprocess.run([load_tool, "sample", "--phase", "pre", "--log", load], check=True)
            stack.enter_context(child([load_tool, "monitor", "--log", load, "--interval", "5",
                                       "--duration", "360"], root / "monitor.log"))

            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"i3580-vde-{secrets.token_hex(8)}"
                return runner

            guest = session.GuestSession(
                medium, root / "ui", profile=PROFILE, runner_factory=make_runner,
                extra_env={"NS_UI_AUTH": "1", "NS_INPUT_LOCKOUT": "1", "NS_2853_ETHER_NDRV": "0",
                           "NS_FILE_MAPPING_GESTALT_OBSERVER": "1", "NS_NVRAM_NATIVE_WIRE": "0"},
                foreground_qualified=True, native=native_nvram.launch_inputs("off"),
                emulator_args=("--ether", f"vde:{endpoint}", "--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            try:
                guest.start()
            except (session.BootAdmissionError, session.LifecycleLeaseNotPublished) as exc:
                raise Unavailable(f"no owned guest slot admitted: {exc}") from exc
            result["lease"] = guest.lease_identity.to_dict()
            result["provenance"], result["launch"] = bind_launch(guest, binary_sha, endpoint, medium)
            try:
                if not drive._await_ready(guest.runner, 130):
                    raise RuntimeError("initial Finder READY missing")
                startup = guest.current_log_slice()
                if not all(token in startup for token in (
                    "[SYSV] osVersion=0x0922", "[S2B-ROM-ADMITTED] family=v02.28",
                    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on",
                    "VDE-NET state=connected initial=1", "host-bridge=attached (backend in [GMAC-NET])",
                    "[CLIPBOARD] host sharing disabled by noclipboard",
                )):
                    raise Unavailable("boot lacked the admitted v02.28 Coherent GMAC/VDE arm")
                console = guest.attach_console()
                echo_leg(guest, console, switch_proc, control, identity, root, result, volume,
                         finder_shadow=args.finder_shadow)
                restarted = restart_from_finder(guest, console)
                if RESET not in guest.log_text()[:restarted.end_offset] or guest.epoch != 1:
                    raise RuntimeError("restart lacked authentic Cuda RESET")
                result["restart"] = asdict(restarted)
                if bind_launch(guest, binary_sha, endpoint, medium) != (
                        result["provenance"], result["launch"]):
                    raise CustodyError("launch changed across Restart")
                # A same-PID reset invalidates the first generation's console.
                console = guest.attach_console()
                echo_leg(guest, console, switch_proc, control, identity, root, result, volume,
                         finder_shadow=args.finder_shadow)
                if result["generations"][0]["nonce"] == result["generations"][1]["nonce"]:
                    raise CustodyError("Echo challenge was reused")
                final, result["shutdown"] = shutdown_from_finder(guest, console)
                check_switch(switch_proc, control, identity)
                later = final[restarted.end_offset:]
                stopped = re.findall(r"^VDE-NET state=stopped opens=(\d+) closes=(\d+) live=0$",
                                     later, re.M)
                if (POWERDOWN not in later or not drive.clean_shutdown(
                        result["shutdown"]["exit_code"], later)
                        or not any(opens == closes != "0" for opens, closes in stopped)
                        or (outcome := result["shutdown"]["slot_outcome"]) is None
                        or outcome["lease_exit_status"] is None):
                    raise RuntimeError("authentic Shut Down or balanced VDE teardown incomplete")
                if failure_bundle.analyze_dserr(final).status == "error":
                    raise RuntimeError("nonzero guest DSErr in the completed log")
                if bind_launch(guest, binary_sha, endpoint, medium) != (
                        result["provenance"], result["launch"]):
                    raise CustodyError("launch or pinned binary changed before completion")
                result["shutdown"]["powerdown"] = True
                result["bootLogReceipts"] = fast_path.receipts(
                    final, runner="net-vde-922", best_effort_warning=True,
                )
                with (root / "load.report.txt").open("x") as report:
                    # An invaded load sample is context for this functional run.
                    subprocess.run([load_tool, "report", "--phase", "during", "--log", load],
                                   stdout=report, check=False)
                (root / "lease.snapshot").write_text(guest.runner.read_run_file("lease.snapshot"))
                guest.runner.copy_artifacts(root)
                result["verdict"] = "PASS"
                with guest.runner.scored_publication(root, result) as stage:
                    write_result(stage / "result.json", result)
            except Exception:
                try:
                    guest.runner.copy_artifacts(root)
                except (OSError, session.LifecycleLeaseError) as exc:
                    result["artifact_refusal"] = str(exc)
                raise
    except (session.LifecycleLeaseError, CustodyError, KeyError, ValueError) as exc:
        result.update(verdict="FATAL-HARNESS", reason=str(exc))
    except (Unavailable, FileNotFoundError, native_nvram.Unavailable, session.CloneRefused) as exc:
        result.update(verdict="UNMEASURED", reason=str(exc))
    except Exception as exc:
        result.update(verdict="FAIL", reason=f"{type(exc).__name__}: {exc}")
    finally:
        drive.reactor_shutdown()
        if result["verdict"] != "PASS":
            write_result(root / "result.json", result)
    print(f"E2E-NET-VDE-922: {result['verdict']} {result.get('reason', '')} ({root})", flush=True)
    return {"PASS": 0, "FAIL": 1, "UNMEASURED": 3, "FATAL-HARNESS": 4}[result["verdict"]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path)
    parser.add_argument("--artifact-dir", type=Path, default=session.E2E_DIR / "artifacts" /
                        f"net-vde-922-{time.strftime('%Y%m%d-%H%M%S')}-{secrets.token_hex(4)}")
    parser.add_argument("--finder-shadow", action="store_true",
                        help="Compare experimental Finder memory in each generation (diagnostic only)")
    args = parser.parse_args()
    try:
        switch = prerequisites(args.system)
    except Unavailable as exc:
        print(f"E2E-NET-VDE-922: UNMEASURED {exc}")
        return 3
    return run(args, switch)


if __name__ == "__main__":
    sys.exit(main())
