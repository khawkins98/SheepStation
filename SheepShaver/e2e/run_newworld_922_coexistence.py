#!/usr/bin/env python3
"""#1009 Gate A: Mac OS 9.2.2 (v02.28) Option 1A + 5-volume coexistence acceptance."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
TOOLS = REPO / "SheepShaver" / "tools"
for entry in (HERE, TOOLS):
    if str(entry) not in sys.path:
        sys.path.insert(0, str(entry))

from sse2e import (
    disk_probe,
    fast_path,
    finder,
    guest_software_update as gsu,
    menus,
    native_nvram,
    rpc,
    session,
    shutdown_wait,
    siliconsheep,
    uidump,
    vm_policy,
    volumes,
    waits,
)
from sse2e.harness_boot import mark_test_boot
import run_installed_target_check as itc
import run_newworld
import run_writable_volumes as rwv

DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-import-source.dsk")
DEFAULT_PREFS = TOOLS / "prefs-templates" / "newworld-native-product-v0228.prefs"
NATIVE_HFSPLUS = TOOLS / "native-hfsplus.py"
DEFAULT_WORKDISK_BYTES = 32 * 1024 * 1024

_ROM_RE = re.compile(r"rom=([^\s]+)")
_OSVERSION_RE = re.compile(r"osVersion=(0x[0-9a-fA-F]+)")
_VNC_PORT_RE = re.compile(r"Listening for VNC connections on TCP port (\d+)")
_UNIT62_RE = re.compile(r"\[EXTFS-UNIT62\] decision=([^\s]+)(?:.*UT\[62\]=([^\s]+))?")
_CLASSIC_REFNUM_RE = re.compile(r"\[DISK-CLASSIC\] refnum: unit (\d+) is free -> refnum (-\d+)")
_CLASSIC_MOUNT_RE = re.compile(r"\[DISK-CLASSIC\] MOUNTED drive=(\d+) refnum=(-\d+) name='([^']*)'")
_DQE_RE = re.compile(r"dqe#\d+\s+drive=(\d+)\s+refnum=(-\d+)\s+inPlace=(\d+)\s+blocks=(\d+)")
_VCB_RE = re.compile(r"vcb#\d+\s+drive=(\d+)\s+refnum=(-\d+)\s+sig=(0x[0-9a-fA-F]+)\s+name='([^']*)'")


@dataclass(frozen=True)
class QueueEntry:
    drive: int
    refnum: int
    in_place: int | None = None
    blocks: int | None = None
    sig: str = ""
    name: str = ""


def derive_extfs_prefs(template_path: Path, extfs_dir: Path, out_path: Path) -> dict[str, Any]:
    """Replace `extfs false` with a private shared directory in v02.28 prefs."""
    raw = template_path.read_text(encoding="utf-8")
    needle = "extfs false"
    if needle not in raw:
        raise ValueError(f"{template_path} does not contain exact {needle!r} line")
    rendered = raw.replace(needle, f"extfs {extfs_dir}", 1)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(rendered, encoding="utf-8")
    return {
        "template": str(template_path),
        "prefsPath": str(out_path),
        "extfsDir": str(extfs_dir),
        "replaced": f"{needle} -> extfs {extfs_dir}",
        "sha256": hashlib.sha256(rendered.encode("utf-8")).hexdigest(),
    }


def parse_dump_queues(log_text: str, tag: str) -> tuple[list[QueueEntry], list[QueueEntry]]:
    """Extract DQE and VCB records emitted under `[DISK-CLASSIC] <tag> ...`."""
    prefix = f"[DISK-CLASSIC] {tag} "
    dqes: list[QueueEntry] = []
    vcbs: list[QueueEntry] = []
    for line in log_text.splitlines():
        idx = line.find(prefix)
        if idx < 0:
            continue
        tail = line[idx + len(prefix):]
        dm = _DQE_RE.match(tail)
        if dm:
            dqes.append(QueueEntry(
                drive=int(dm.group(1)),
                refnum=int(dm.group(2)),
                in_place=int(dm.group(3)),
                blocks=int(dm.group(4)),
            ))
            continue
        vm = _VCB_RE.match(tail)
        if vm:
            vcbs.append(QueueEntry(
                drive=int(vm.group(1)),
                refnum=int(vm.group(2)),
                sig=vm.group(3),
                name=vm.group(4),
            ))
    return dqes, vcbs


def parse_option1a_identity(log_text: str) -> dict[str, Any]:
    """Parse Option 1A `.Disk` refnum/unit, unit-62 verdict, ROM, and OS version."""
    unit62_m = _UNIT62_RE.search(log_text)
    ref_m = _CLASSIC_REFNUM_RE.search(log_text)
    rom_m = _ROM_RE.search(log_text)
    os_m = _OSVERSION_RE.search(log_text)
    mount_m = _CLASSIC_MOUNT_RE.search(log_text)
    return {
        "unit62Decision": unit62_m.group(1) if unit62_m else None,
        "unit62Handle": unit62_m.group(2) if unit62_m else None,
        "diskUnit": int(ref_m.group(1)) if ref_m else None,
        "diskRefNum": int(ref_m.group(2)) if ref_m else None,
        "initialMount": (
            {"drive": int(mount_m.group(1)), "refnum": int(mount_m.group(2)), "name": mount_m.group(3)}
            if mount_m else None
        ),
        "rom": rom_m.group(1) if rom_m else None,
        "osVersion": os_m.group(1) if os_m else None,
    }


def verify_five_volume_coexistence(
    vcbs: list[QueueEntry],
    dqes: list[QueueEntry],
    *,
    work1_drive: int,
    work2_drive: int,
    work1_name: str,
    work2_name: str,
) -> dict[str, Any]:
    """Assert 5 simultaneous distinct volumes (Startup ATA, ExtFS, 2 .Disk, ATAPI CD)."""
    by_drive = {v.drive: v for v in vcbs}
    dqe_by_drive = {d.drive: d for d in dqes}
    if 1 not in by_drive or by_drive[1].refnum != -63:
        raise AssertionError(f"ExtFS drive 1 (-63) missing from VCBs: {vcbs}")
    ata_drives = [v for v in vcbs if v.drive != 1 and v.drive not in (work1_drive, work2_drive) and v.refnum == -54]
    if not ata_drives:
        # Startup ATA normally occupies -54; allow any fixed non-ExtFS non-.Disk drive if refnum shifts.
        ata_drives = [
            v for v in vcbs
            if v.drive not in (1, work1_drive, work2_drive)
            and dqe_by_drive.get(v.drive) is not None
            and dqe_by_drive[v.drive].in_place == 8
            and v.sig == "0x482b"
        ]
    if not ata_drives:
        raise AssertionError(f"Startup ATA volume missing from VCBs: {vcbs}")
    startup = ata_drives[0]

    for w_drive, w_name in ((work1_drive, work1_name), (work2_drive, work2_name)):
        vcb = by_drive.get(w_drive)
        dqe = dqe_by_drive.get(w_drive)
        if vcb is None or vcb.name != w_name:
            raise AssertionError(f"Writable volume {w_name!r} at drive {w_drive} missing from {vcbs}")
        if vcb.refnum > -95:
            raise AssertionError(f"Option 1A violated: .Disk drive {w_drive} took refnum {vcb.refnum} (expected <= -95)")
        if dqe is None or dqe.in_place != 8:
            raise AssertionError(f"§4.3 fixed .Disk violated for drive {w_drive}: {dqe}")

    cd_candidates = [
        v for v in vcbs
        if v.drive not in (1, startup.drive, work1_drive, work2_drive)
        and v.refnum != by_drive[work1_drive].refnum
    ]
    if len(cd_candidates) != 1:
        raise AssertionError(f"Expected 1 ATAPI CD volume alongside 4 disks, got {cd_candidates} in {vcbs}")
    cd_vcb = cd_candidates[0]
    if len({1, startup.drive, work1_drive, work2_drive, cd_vcb.drive}) != 5:
        raise AssertionError(f"Expected 5 distinct drive numbers, got {vcbs}")
    return {
        "startup": {"drive": startup.drive, "refnum": startup.refnum, "name": startup.name},
        "extfs": {"drive": 1, "refnum": -63, "name": by_drive[1].name},
        "work1": {"drive": work1_drive, "refnum": by_drive[work1_drive].refnum, "name": work1_name},
        "work2": {"drive": work2_drive, "refnum": by_drive[work2_drive].refnum, "name": work2_name},
        "cd": {"drive": cd_vcb.drive, "refnum": cd_vcb.refnum, "name": cd_vcb.name},
    }


def binary_provenance(binary: Path) -> dict[str, Any]:
    """Compute sha256 and Mach-O LC_UUID for the emulator binary."""
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    uuids: list[str] = []
    res = subprocess.run(["/usr/bin/otool", "-l", str(binary)], text=True, capture_output=True)
    if res.returncode == 0:
        for line in res.stdout.splitlines():
            s = line.strip()
            if s.startswith("uuid "):
                uuids.append(s.split(None, 1)[1])
    return {"path": str(binary), "sha256": digest, "lcUuid": uuids}


def _create_writable_hfsplus(image: Path, name: str, size_bytes: int = DEFAULT_WORKDISK_BYTES) -> None:
    subprocess.run(
        [sys.executable, str(NATIVE_HFSPLUS), "create", "--image", str(image),
         "--size", str(size_bytes), "--name", name],
        check=True,
    )
    subprocess.run([sys.executable, str(NATIVE_HFSPLUS), "verify", "--image", str(image)], check=True)


def _dump_queues_and_parse(
    probe: disk_probe.GuestProbe,
    boot_log: Path,
    tag: str,
    proc: subprocess.Popen[str],
) -> tuple[list[QueueEntry], list[QueueEntry]]:
    reply = probe.dump_queues(tag)
    marker = f"[DISK-PROBE] {reply.seq} queues dumped"
    text, hit = run_newworld.wait_for_text(boot_log, marker, 30.0, proc)
    if hit is None:
        raise TimeoutError(f"Guest probe dump_queues({tag!r}) did not log {marker!r}")
    return parse_dump_queues(text, tag)


def _wait_cd_mount(
    probe: disk_probe.GuestProbe,
    boot_log: Path,
    tag: str,
    proc: subprocess.Popen[str],
    *,
    excluded_drives: set[int],
    timeout_s: float = 45.0,
) -> tuple[list[QueueEntry], list[QueueEntry]]:
    deadline = time.monotonic() + timeout_s
    attempt = 0
    while time.monotonic() < deadline:
        attempt += 1
        dqes, vcbs = _dump_queues_and_parse(probe, boot_log, f"{tag}-{attempt}", proc)
        if any(v.drive not in excluded_drives for v in vcbs):
            return dqes, vcbs
        time.sleep(0.5)
    raise TimeoutError(f"ATAPI CD VCB did not mount within {timeout_s}s")


def _wait_cd_absent(
    probe: disk_probe.GuestProbe,
    boot_log: Path,
    tag: str,
    proc: subprocess.Popen[str],
    *,
    cd_drive: int,
    timeout_s: float = 30.0,
) -> tuple[list[QueueEntry], list[QueueEntry]]:
    deadline = time.monotonic() + timeout_s
    attempt = 0
    while time.monotonic() < deadline:
        attempt += 1
        dqes, vcbs = _dump_queues_and_parse(probe, boot_log, f"{tag}-{attempt}", proc)
        if not any(v.drive == cd_drive for v in vcbs):
            return dqes, vcbs
        time.sleep(0.5)
    raise TimeoutError(f"ATAPI CD VCB (drive {cd_drive}) remained mounted after eject")


def _assert_guest_write_stat(
    probe: disk_probe.GuestProbe,
    drive: int,
    filename: str,
    payload: bytes,
    *,
    check_listing: bool = True,
) -> dict[str, Any]:
    w = probe.write_file(drive, filename, payload)
    if w.field("create_err") not in ("0", "-48") or w.field("write_err") != "0" or w.field("close_err") != "0":
        raise AssertionError(f"File Manager write failed on drive {drive} {filename!r}: {w.body}")
    st = probe.stat(drive, filename)
    if st.field("err") != "0" or st.field("lglen") != str(len(payload)):
        raise AssertionError(f"File Manager stat mismatch on drive {drive} {filename!r}: {st.body}")
    out: dict[str, Any] = {"write": w.body, "stat": st.body}
    if check_listing:
        listing = probe.list_volume(drive)
        if filename not in listing.names():
            raise AssertionError(f"{filename!r} absent from drive {drive} listing: {listing.names()}")
        out["namesSample"] = list(listing.names())[:12]
    return out


def _finder_desktop_with_menu(snap: uidump.Snapshot) -> bool:
    return bool(
        finder.is_desktop_front(snap)
        and snap.menu_bar is not None
        and any(m.title == "Special" for m in snap.menu_bar.menus)
    )


def _select_desktop_volume(
    volume_name: str,
    *,
    vnc_conn: Any,
    ui_dir: Path,
    arm_dir: Path,
    target_snap: Any,
    alive: Any,
    log_fn: Any = None,
) -> uidump.Snapshot:
    """Close Finder windows to Desktop and select ``volume_name`` by typeahead."""
    finder.close_to_desktop(
        None,
        vnc=vnc_conn,
        dump_dir=ui_dir,
        artifacts_dir=arm_dir,
        snapshot_fn=target_snap,
        alive=alive,
        log_fn=log_fn,
        focus_desktop=True,
    )
    waits.wait_for_snapshot(
        target_snap,
        _finder_desktop_with_menu,
        step=f"desktop_ready_{volume_name}",
        timeout=20.0,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=arm_dir,
    )
    vnc_conn.key("esc")
    time.sleep(0.1)
    vnc_conn.type_text(volume_name, delay=0.06)
    time.sleep(uidump.FINDER_SELECT_SETTLE)
    return waits.wait_for_snapshot(
        target_snap,
        _finder_desktop_with_menu,
        step=f"desktop_select_{volume_name}",
        timeout=20.0,
        alive=alive,
        log_fn=log_fn,
        artifacts_dir=arm_dir,
    )


def _wait_vnc_port(boot_log: Path, timeout_s: float = 60.0) -> int:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if boot_log.exists():
            m = _VNC_PORT_RE.search(boot_log.read_text(errors="replace"))
            if m:
                return int(m.group(1))
        time.sleep(0.1)
    raise TimeoutError("VNC listening port did not appear in boot.log")


def _run_arm(
    *,
    mode: str,
    artifacts: Path,
    system_src: Path,
    optical_iso: Path,
    native_nvram_mode: str,
    binary: Path,
) -> dict[str, Any]:
    arm_dir = artifacts / mode
    arm_dir.mkdir(parents=True, exist_ok=True)
    ui_dir = arm_dir / "ui"
    ui_dir.mkdir(exist_ok=True)

    native = native_nvram.launch_inputs(native_nvram_mode) if native_nvram_mode == "on" else None
    work = Path(tempfile.mkdtemp(prefix=f"i1009-{mode}-", dir="/tmp"))
    shared_dir = work / "extfs-shared"
    shared_dir.mkdir()
    seed_payload = f"gate-a-{mode}-extfs-seed\n".encode("ascii")
    (shared_dir / "host-seed.txt").write_bytes(seed_payload)
    probe_dir = work / "probe"
    probe_dir.mkdir()

    proc: subprocess.Popen[str] | None = None
    vnc_conn: Any = None
    rpc_client: rpc.RpcClient | None = None
    reader: run_newworld.OutputReader | None = None
    boot_log: Path | None = None

    try:
        sys_clone = work / "system.dsk"
        itc.clone_disk(system_src, sys_clone)
        gsu.apply_off(sys_clone, source=system_src)

        w1_name = "WorkDisk1"
        w2_name = "LibDisk2"
        w1_path = work / "workdisk1.dsk"
        w2_path = work / "libdisk2.dsk"
        _create_writable_hfsplus(w1_path, w1_name)
        _create_writable_hfsplus(w2_path, w2_name)

        prefs_info = derive_extfs_prefs(DEFAULT_PREFS, shared_dir, arm_dir / "derived.prefs")

        boot_lock = TOOLS / "ns-boot-lock.sh"
        sheep = TOOLS / "sheep"
        cmd = [
            "bash", str(boot_lock), "shared", "--purpose", f"i1009 gate-a {mode}", "--",
            str(sheep), "boot", "--profile", "newworld-native-product-v0228",
            "--system", str(sys_clone), "--timeout", "420",
            "--env", "NS_SHEEPSSL=0",
            "--env", "NS_M18_DISK_CLASSIC=1",
            "--env", "NS_M18_DISK_CLASSIC_DELAY=5",
            "--env", "NS_M18_DISK_CLASSIC_EXTFS_PROBE=1",
            "--env", f"NS_M18_DISK_VOLUME_PROBE_DIR={probe_dir}",
            "--env", "NS_UI_AUTH=1",
            "--env", f"NS_UI_DUMP_DIR={ui_dir}",
            "--env", "NS_UI_FOREGROUND_SNAPSHOT=1",
            "--env", "NS_INPUT_LOCKOUT=1",
        ]
        for k, v in siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY.items():
            cmd += ["--env", f"{k}={v}"]
        if mode == "workdisk":
            cmd += ["--env", f"NS_M18_DISK_CLASSIC_IMAGE={w1_path}"]
        if native is not None:
            for item in native.env:
                cmd += ["--env", item]
        console_env: dict[str, str] = {}
        session.apply_console_transport_env(console_env)
        for k, v in console_env.items():
            cmd += ["--env", f"{k}={v}"]
        cmd += ["--", "--prefs", str(arm_dir / "derived.prefs"), "--label", f"i1009-gate-a-{mode}"]
        if native is not None:
            cmd += ["--", *native.trailing]
        cmd = mark_test_boot(cmd)

        env = {**os.environ, "NS_SLOT_BINARY": str(binary)}
        pass_fds = native.pass_fds if native is not None else ()
        proc = subprocess.Popen(
            cmd, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, bufsize=1, pass_fds=pass_fds, env=env,
        )
        reader = run_newworld.OutputReader(proc)
        # Allow generous launch wait so ns-boot-lock.sh shared queueing never trips a false timeout.
        boot_log = run_newworld.wait_for_launch(reader, proc, 480.0)
        if boot_log is None:
            raise RuntimeError("emulator did not publish boot.log")

        text, ready = run_newworld.wait_for_text(boot_log, "[READY] desktop settled", 180.0, proc)
        if ready is None:
            raise TimeoutError("guest did not reach [READY] desktop settled")

        if mode == "empty":
            text, opened = run_newworld.wait_for_text(
                boot_log, "[DISK-CLASSIC] driver open with no startup image", 60.0, proc)
            if opened is None:
                raise TimeoutError("Option 1A empty launch did not open .Disk driver")
        else:
            text, mounted = run_newworld.wait_for_text(
                boot_log, f"[DISK-CLASSIC] MOUNTED", 60.0, proc)
            if mounted is None:
                raise TimeoutError("Work Disk launch did not mount WorkDisk1")

        text, extfs_ok = run_newworld.wait_for_text(
            boot_log, "[DISK-CLASSIC-EXTFS] post-install: PASS", 60.0, proc)
        if extfs_ok is None:
            raise TimeoutError("ExtFS post-install probe did not pass")

        opt1a_id = parse_option1a_identity(text)
        if opt1a_id["rom"] != "v02.28" or opt1a_id["osVersion"] != "0x0922":
            raise AssertionError(f"Expected 9.2.2 v02.28, got {opt1a_id}")
        if opt1a_id["diskRefNum"] is None or opt1a_id["diskRefNum"] > -95:
            raise AssertionError(f"Expected .Disk high refnum <= -95 under Option 1A, got {opt1a_id}")

        sock = rpc.socket_path_from_log(text)
        if sock is None:
            raise RuntimeError("RPC socket path absent from boot.log")
        rpc_client = rpc.RpcClient.connect(sock, timeout=15.0)
        probe = disk_probe.GuestProbe(probe_dir)
        ping = probe.ping(timeout=60.0)
        if ping.cannot_measure:
            raise AssertionError(f"GuestProbe ping unavailable: {ping.body}")

        _, vcbs0 = _dump_queues_and_parse(probe, boot_log, "baseline", proc)
        baseline_drives = {v.drive for v in vcbs0}

        # Attach writable disks + ATAPI CD for simultaneous 5-volume coexistence.
        if mode == "empty":
            st1 = volumes.attach(rpc_client, str(w1_path))
            if not st1.ok:
                raise AssertionError(f"attach WorkDisk1 failed: {st1.describe()}")
            ent1 = rwv.wait_for_mount(rpc_client, str(w1_path), 30.0)
            work1_drive = ent1.drive
        else:
            ent1 = rwv.wait_for_mount(rpc_client, str(w1_path), 30.0)
            work1_drive = ent1.drive

        st2 = volumes.attach(rpc_client, str(w2_path))
        if not st2.ok:
            raise AssertionError(f"attach LibDisk2 failed: {st2.describe()}")
        ent2 = rwv.wait_for_mount(rpc_client, str(w2_path), 30.0)
        work2_drive = ent2.drive
        if work2_drive == work1_drive:
            raise AssertionError(f"WorkDisk1 and LibDisk2 collided on drive {work1_drive}")

        opt_ins = volumes.optical_insert(rpc_client, str(optical_iso))
        if not opt_ins.get("ok") or not opt_ins.get("present"):
            raise AssertionError(f"optical_insert failed: {opt_ins}")
        gen1 = int(opt_ins["generation"])

        excluded5 = baseline_drives | {work1_drive, work2_drive}
        dqes5, vcbs5 = _wait_cd_mount(
            probe, boot_log, "coexist5", proc,
            excluded_drives=excluded5,
        )
        summary5 = verify_five_volume_coexistence(
            vcbs5, dqes5,
            work1_drive=work1_drive, work2_drive=work2_drive,
            work1_name=w1_name, work2_name=w2_name,
        )
        cd_drive = summary5["cd"]["drive"]
        cd_name = summary5["cd"]["name"]

        # Guest File Manager R/W I/O across both writable .Disk volumes, CD read, ExtFS R/W.
        w1_payload = f"{mode}-w1-io".encode("ascii")
        w2_payload = f"{mode}-w2-io".encode("ascii")
        extfs_payload = f"{mode}-extfs-io".encode("ascii")
        w1_io = _assert_guest_write_stat(probe, work1_drive, "gatea-w1.txt", w1_payload)
        w2_io = _assert_guest_write_stat(probe, work2_drive, "gatea-w2.txt", w2_payload)
        cd_list = probe.list_volume(cd_drive)
        if not cd_list.names():
            raise AssertionError(f"ATAPI CD root listing unexpectedly empty on drive {cd_drive}")
        # Use stat (PBHGetFInfo by name, ioFDirIndex=0) for ExtFS: shared/extfs.cpp
        # returns fnfErr on directories at ioFDirIndex>=1, stopping root listing early.
        extfs_seed = probe.stat(1, "host-seed.txt")
        if extfs_seed.field("err") != "0" or int(extfs_seed.field("lglen") or 0) != len(seed_payload):
            raise AssertionError(f"ExtFS host-seed.txt stat mismatch on drive 1: {extfs_seed.body}")
        extfs_rw = _assert_guest_write_stat(
            probe, 1, "gatea-extfs.txt", extfs_payload, check_listing=False,
        )
        if (shared_dir / "gatea-extfs.txt").read_bytes() != extfs_payload:
            raise AssertionError("ExtFS guest write bytes mismatch on host")

        extra: dict[str, Any] = {}
        if mode == "empty":
            # Verify fixed .Disk has Special->Eject disabled in Finder, then detach/reattach W2.
            legacy_port = _wait_vnc_port(boot_log) if session.resolve_console_transport() == "vnc" else None
            vnc_conn = session.open_console_for_log(boot_log, legacy_port=legacy_port)
            target_snap = lambda **_kw: uidump.retry_unavailable(ui_dir, timeout=5.0)
            alive_fn = lambda: proc.poll() is None
            log_fn = lambda: boot_log.read_text(errors="replace")
            # Inserting the 9.2.2 installer CD auto-opens its saved Finder window; close to Desktop first.
            finder.close_to_desktop(
                None, vnc=vnc_conn, dump_dir=ui_dir, artifacts_dir=arm_dir,
                snapshot_fn=target_snap, alive=alive_fn, log_fn=log_fn, focus_desktop=True,
            )
            finder.open_volume(
                None, w1_name, vnc=vnc_conn, dump_dir=ui_dir, artifacts_dir=arm_dir,
                snapshot_fn=target_snap, alive=alive_fn, log_fn=log_fn,
            )
            w1_snap = _select_desktop_volume(
                w1_name,
                vnc_conn=vnc_conn,
                ui_dir=ui_dir,
                arm_dir=arm_dir,
                target_snap=target_snap,
                alive=alive_fn,
                log_fn=log_fn,
            )
            w1_eject_item = uidump.find_menu_item(w1_snap, "Eject", menu="Special")
            if w1_eject_item is not None and w1_eject_item.enabled:
                raise AssertionError("Fixed .Disk WorkDisk1 unexpectedly had Special->Eject enabled")

            det = volumes.detach(rpc_client, str(w2_path))
            if not det.ok:
                raise AssertionError(f"detach LibDisk2 failed: {det.describe()}")
            _, vcbs_det = _dump_queues_and_parse(probe, boot_log, "after-detach-w2", proc)
            if any(v.drive == work2_drive for v in vcbs_det) or len(vcbs_det) != 4:
                raise AssertionError(f"Expected 4 VCBs after detaching drive {work2_drive}, got {vcbs_det}")
            st_w1_still = probe.stat(work1_drive, "gatea-w1.txt")
            if st_w1_still.field("err") != "0":
                raise AssertionError(f"WorkDisk1 lost gatea-w1.txt after W2 detach: {st_w1_still.body}")

            reat = volumes.attach(rpc_client, str(w2_path))
            if not reat.ok:
                raise AssertionError(f"reattach LibDisk2 failed: {reat.describe()}")
            ent2_re = rwv.wait_for_mount(rpc_client, str(w2_path), 30.0)
            if ent2_re.drive != work2_drive:
                raise AssertionError(f"Drive number not reused across detach/reattach: {work2_drive} -> {ent2_re.drive}")
            dqes_re, vcbs_re = _dump_queues_and_parse(probe, boot_log, "after-reattach-w2", proc)
            verify_five_volume_coexistence(
                vcbs_re, dqes_re,
                work1_drive=work1_drive, work2_drive=work2_drive,
                work1_name=w1_name, work2_name=w2_name,
            )
            st_w2_re = probe.stat(work2_drive, "gatea-w2.txt")
            if st_w2_re.field("err") != "0" or st_w2_re.field("lglen") != str(len(w2_payload)):
                raise AssertionError(f"gatea-w2.txt lost across detach/reattach: {st_w2_re.body}")

            # Coherence window with real host hdiutil attach/write/detach (verifies O_EXLOCK release).
            wopen_deadline = time.monotonic() + 15.0
            while True:
                wopen = volumes.window_open(rpc_client, str(w2_path))
                if wopen.ok:
                    break
                if wopen.busy and time.monotonic() < wopen_deadline:
                    time.sleep(0.5)
                    continue
                raise AssertionError(f"window_open failed for host hdiutil coherence: {wopen}")
            hfs_home = work / "w2-hfs-home"
            hfs_state = hfs_home / "mount.json"
            win_payload = b"gatea-hdiutil-coherence\n"
            try:
                subprocess.run(
                    ["python3", str(NATIVE_HFSPLUS), "attach", "--image", str(w2_path), "--state", str(hfs_state)],
                    check=True,
                )
                (hfs_home / "volume" / "gatea-window.txt").write_bytes(win_payload)
                subprocess.run(
                    ["python3", str(NATIVE_HFSPLUS), "detach", "--state", str(hfs_state)],
                    check=True,
                )
            finally:
                if hfs_state.exists():
                    subprocess.run(
                        ["python3", str(NATIVE_HFSPLUS), "detach", "--state", str(hfs_state)],
                        check=False,
                    )
            wclose = volumes.window_close(rpc_client, str(w2_path))
            if not wclose.ok:
                raise AssertionError(f"window_close failed after host hdiutil coherence: {wclose}")
            ent2_win = rwv.wait_for_mount(rpc_client, str(w2_path), 30.0)
            st_win = probe.stat(ent2_win.drive, "gatea-window.txt")
            if st_win.field("err") != "0" or int(st_win.field("lglen") or 0) != len(win_payload):
                raise AssertionError(f"Guest did not see host window file gatea-window.txt: {st_win.body}")

            # Authentic Finder Cmd+E eject on ATAPI CD, then RPC reinsert.
            finder.close_to_desktop(
                None, vnc=vnc_conn, dump_dir=ui_dir, artifacts_dir=arm_dir,
                snapshot_fn=target_snap, alive=alive_fn, log_fn=log_fn, focus_desktop=True,
            )
            finder.open_volume(
                None, cd_name, vnc=vnc_conn, dump_dir=ui_dir, artifacts_dir=arm_dir,
                snapshot_fn=target_snap, alive=alive_fn, log_fn=log_fn,
            )
            cd_snap = _select_desktop_volume(
                cd_name,
                vnc_conn=vnc_conn,
                ui_dir=ui_dir,
                arm_dir=arm_dir,
                target_snap=target_snap,
                alive=alive_fn,
                log_fn=log_fn,
            )
            cd_eject_item = uidump.find_menu_item(cd_snap, "Eject", menu="Special")
            if cd_eject_item is None or not cd_eject_item.enabled:
                raise AssertionError(f"Expected Special->Eject enabled on ATAPI CD {cd_name!r}, got {cd_eject_item}")
            menu_res = menus.select_menu(None, "Special", "Eject", vnc=vnc_conn, snapshot=cd_snap)
            _, guest_ej = run_newworld.wait_for_text(boot_log, "[ATAPI-MEDIA] guest-ejected", 20.0, proc)
            if guest_ej is None:
                raise TimeoutError("Emulator did not log [ATAPI-MEDIA] guest-ejected after Cmd+E")
            _, vcbs_no_cd = _wait_cd_absent(probe, boot_log, "after-cd-eject", proc, cd_drive=cd_drive)
            if len(vcbs_no_cd) != 4:
                raise AssertionError(f"Expected 4 remaining VCBs after CD eject, got {vcbs_no_cd}")

            opt_reins = volumes.optical_insert(rpc_client, str(optical_iso))
            if not opt_reins.get("ok") or not opt_reins.get("present"):
                raise AssertionError(f"CD reinsert after Cmd+E failed: {opt_reins}")
            gen2 = int(opt_reins["generation"])
            if gen2 <= gen1:
                raise AssertionError(f"Expected optical generation to increment ({gen1} -> {gen2})")
            dqes_cd_re, vcbs_cd_re = _wait_cd_mount(
                probe, boot_log, "after-cd-reinsert", proc,
                excluded_drives={1, summary5["startup"]["drive"], work1_drive, work2_drive},
            )
            summary_re = verify_five_volume_coexistence(
                vcbs_cd_re, dqes_cd_re,
                work1_drive=work1_drive, work2_drive=work2_drive,
                work1_name=w1_name, work2_name=w2_name,
            )
            cd_list_re = probe.list_volume(summary_re["cd"]["drive"])
            if not cd_list_re.names():
                raise AssertionError("Re-inserted ATAPI CD listing unexpectedly empty")

            extra = {
                "work1FinderEjectEnabled": bool(w1_eject_item.enabled) if w1_eject_item else False,
                "detachReattachDriveReuse": {"before": work2_drive, "after": ent2_re.drive, "stat": st_w2_re.body},
                "hostHdiutilCoherence": {"drive": ent2_win.drive, "stat": st_win.body},
                "cdCmdEEject": {"method": menu_res.method, "cmdKey": menu_res.cmd_key, "genBefore": gen1, "genAfter": gen2},
                "reinsertFiveVolumes": summary_re,
            }

        # Final ExtFS write + authentic POWERDOWN.
        extfs_end_payload = f"{mode}-end".encode("ascii")
        extfs_end = _assert_guest_write_stat(
            probe, 1, "gatea-extfs-end.txt", extfs_end_payload, check_listing=False,
        )
        if (shared_dir / "gatea-extfs-end.txt").read_bytes() != extfs_end_payload:
            raise AssertionError("ExtFS post-coexistence write bytes mismatch on host")

        rpc_client.close()
        rpc_client = None
        if vnc_conn is not None:
            vnc_conn.close()
            vnc_conn = None

        pid = itc.lease_emulator_pid(boot_log)
        if pid is None:
            raise RuntimeError("No lease-matched emu_pid in boot.log")
        tail = shutdown_wait.LogTail(boot_log)
        os.kill(pid, signal.SIGUSR1)
        waited = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(proc),
            read_log=tail.read,
            policy=shutdown_wait.WaitPolicy.for_base(90.0),
        )
        if proc.poll() is None:
            itc.stop_owned_launcher(proc)
        reader.thread.join(timeout=5.0)

        final_text = boot_log.read_text(errors="replace")
        (arm_dir / "boot.log").write_text(final_text, encoding="utf-8")
        opt1a_id = parse_option1a_identity(final_text)
        if opt1a_id["unit62Decision"] != "SKIPPED-UNIT62-ALREADY-LIVE":
            raise AssertionError(f"Expected Unit 62 skipped-live on 9.2.2, got {opt1a_id}")
        dserr = itc._screen_verdict().dserr_from_log(final_text)
        vm_ev = vm_policy.read(final_text)
        vm_failures = vm_policy.policy_failures(final_text, disk_asks_for_vm=True)
        fp = fast_path.receipts(final_text, runner="newworld-922-coexistence")
        nv = native_nvram.witness(final_text, native_nvram_mode)
        wd = waited.to_dict()
        powerdown = "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete." in final_text

        if not powerdown or wd.get("outcome") != "exited" or wd.get("exitCode") != 0:
            raise AssertionError(f"Clean POWERDOWN failed: powerdown={powerdown} wait={wd}")
        if dserr.get("status") != "clean":
            raise AssertionError(f"DSErrCode [$AF0] not clean: {dserr}")
        if vm_failures:
            raise AssertionError(f"Coherent VM-on policy failures: {vm_failures}")
        if not nv.get("ok"):
            raise AssertionError(f"Native NVRAM witness failed: {nv}")

        return {
            "mode": mode,
            "prefs": prefs_info,
            "option1a": opt1a_id,
            "vm": {"label": vm_ev.label(), "failures": vm_failures},
            "fiveVolumes": summary5,
            "guestIo": {
                "work1": w1_io,
                "work2": w2_io,
                "cdSample": list(cd_list.names())[:10],
                "extfsSeed": extfs_seed.body,
                "extfsMid": extfs_rw,
                "extfsEnd": extfs_end,
            },
            "extra": extra,
            "dserr": dserr,
            "nvram": nv,
            "fastPath": fp,
            "shutdown": {"powerdown": powerdown, **wd},
        }
    finally:
        if rpc_client is not None:
            try:
                rpc_client.close()
            except Exception:
                pass
        if vnc_conn is not None:
            try:
                vnc_conn.close()
            except Exception:
                pass
        if proc is not None and proc.poll() is None:
            itc.stop_owned_launcher(proc)
        if boot_log is not None and boot_log.exists():
            try:
                (arm_dir / "boot.log").write_text(boot_log.read_text(errors="replace"), encoding="utf-8")
            except OSError:
                pass
        shutil.rmtree(work, ignore_errors=True)


def _run_child_arm(mode: str, args: argparse.Namespace, artifacts: Path) -> dict[str, Any]:
    cmd = [
        sys.executable, str(Path(__file__).resolve()),
        "--mode", mode,
        "--artifacts", str(artifacts),
        "--system", str(args.system),
        "--optical", str(args.optical),
        "--native-nvram", args.native_nvram,
        "--binary", str(args.binary),
    ]
    subprocess.run(cmd, check=True)
    return json.loads((artifacts / mode / "receipt.json").read_text(encoding="utf-8"))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mode", choices=("all", "empty", "workdisk"), default="all")
    ap.add_argument("--artifacts", type=Path, default=None)
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--optical", type=Path, default=None)
    ap.add_argument("--binary", type=Path, default=REPO / "SheepShaver" / "src" / "Unix" / "SheepShaver")
    native_nvram.add_argument(ap)
    args = ap.parse_args(argv)

    if args.optical is None:
        args.optical = run_newworld.resolve_asset("iso-922")
    artifacts = (args.artifacts or Path(tempfile.mkdtemp(prefix="e2e-922-coexist-", dir="/tmp"))).resolve()
    artifacts.mkdir(parents=True, exist_ok=True)

    if args.mode == "all":
        results = {
            arm: _run_child_arm(arm, args, artifacts)
            for arm in ("empty", "workdisk")
        }
        summary = {
            "gate": "1009-gate-a",
            "binary": binary_provenance(args.binary.resolve()),
            "systemSource": str(args.system),
            "opticalIso": str(args.optical),
            "arms": results,
        }
        (artifacts / "receipt.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(f"PASS: 9.2.2 Option 1A + 5-volume coexistence (empty + workdisk); artifacts={artifacts}")
        return 0

    if args.native_nvram == "on" and not native_nvram.wrapped():
        nvram_root = artifacts / args.mode / "native-nvram"
        shutil.rmtree(nvram_root, ignore_errors=True)
        forwarded = [
            "--mode", args.mode,
            "--artifacts", str(artifacts),
            "--system", str(args.system),
            "--optical", str(args.optical),
            "--native-nvram", args.native_nvram,
            "--binary", str(args.binary),
        ]
        return native_nvram.wrap(forwarded, Path(__file__).resolve(), nvram_root)

    receipt = _run_arm(
        mode=args.mode,
        artifacts=artifacts,
        system_src=args.system.resolve(),
        optical_iso=args.optical.resolve(),
        native_nvram_mode=args.native_nvram,
        binary=args.binary.resolve(),
    )
    receipt["binary"] = binary_provenance(args.binary.resolve())
    (artifacts / args.mode / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(f"PASS: 9.2.2 coexistence arm={args.mode}; artifacts={artifacts / args.mode}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
