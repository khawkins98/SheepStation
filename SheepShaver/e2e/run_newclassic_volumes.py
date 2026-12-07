#!/usr/bin/env python3
"""Non-gating #3738 verification runner for #1012 runtime `.Disk` volumes on New Classic.

Runs on `newclassic-disk-922` (universal Mac OS 9.2.2, v02.28 ROM, `architecture=newclassic`,
guest VM off by design, `NS_PK_DISK_RW=1`) and verifies:
  1. Initial `volume_list` + boot-disk safety (`attach(boot)` -> `already`,
     `detach(boot)` -> `refused-busy` -47, leaving the #2899 system disk untouched).
  2. Flat HFS runtime `attach`, guest File Manager `list`/`write`/`stat`, boundary B1
     (`hold` -> `window_open` `refused-busy` -47 -> `release`), coherence window
     host write + `window_close` guest visibility, `hfs_verify`, and `detach`.
  3. `sheep stage` APM HFS+ software volume (`apm-hfsplus-data`) `attach`, guest
     `list`/`write`/`stat`, cache copy-on-attach invariance, and authentic `SIGUSR1`
     Shut Down while the secondary APM volume remains mounted (`EXIT=0`, `$AF0=0000`
     clean, `[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.`,
     `[DUMP-DONE]`).
  4. Optional `--extfs <dir>` / `--check-extfs` coexistence with ExtFS (`Unix`).

Explicitly out of scope (parked per #3738 / SPEC.md Section 3.3):
  - Multi-partition APM disks (`find_hfs_partition()` in `shared/disk.cpp` stops at the
    first `Apple_HFS` partition).
  - `.AppleCD` / `RPC_METHOD_OPTICAL_INSERT` (`ns_runtime_optical_insert()` routes
    through `MMIOBusWithRegion(ATA_CORE99_BASE, ...)`, absent on New Classic, and
    `newclassic-v0228.prefs` sets `nocdrom true`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

import machfs

import hfs_verify
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (disk, disk_probe, fast_path, hle_disk, newworld, rpc, session, shutdown_wait,
                   volumes)

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from sheeplib import media  # noqa: E402


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
PREFS_TEMPLATE = SHEEPSHAVER / "tools/prefs-templates/newclassic-v0228.prefs"
PROFILE = "newclassic-disk-922"
ARTIFACT_ROOT = Path("/tmp/e2e-newclassic-volumes")
ARTIFACT_MAX_AGE_HOURS = 6.0

FLAT_VOLUME = "NC3738A"
STAGED_VOLUME = "NC3738SW"
HOST_FILE = "HOST3738.TXT"
HOST_BODY = b"written by host through coherence window\r"
GUEST_FLAT_FILE = "NCTEST.TXT"
GUEST_SW_FILE = "SWWRITE.TXT"
EXTFS_HOST_FILE = "HOSTEXT.TXT"
EXTFS_GUEST_FILE = "GUESTEXT.TXT"
FIXTURE_MTIME = 946684800

READY_MARKER = "[READY] desktop settled"
ARCH_RE = re.compile(r"^\[ARCHITECTURE\] architecture=(?P<arch>\S+)", re.MULTILINE)
SYSV_RE = re.compile(r"\[SYSV\] osVersion=(?P<ver>0x[0-9a-fA-F]+)")
II_DISK_RET_RE = re.compile(
    r"\[II-DISK\] seam RETURNED .*?\brefnum=(?P<refnum>-?\d+)\s+installed=(?P<installed>\d+)")
EXTFS_MOUNTED_RE = re.compile(
    r"\[EXTFS\] mounted drive=(?P<drive>-?\d+) fsid=\d+ volume='Unix'")
VERIFY_FLAGS = dict(baseline_quirks=True, altmdb_geometry_only=True)

OUT_OF_SCOPE = {
    "multi_partition_apm": (
        "shared/disk.cpp find_hfs_partition() stops at the first Apple_HFS partition"
    ),
    "apple_cd_optical_hle": (
        "RPC_METHOD_OPTICAL_INSERT routes via MMIOBusWithRegion(ATA_CORE99_BASE), "
        "absent on New Classic; newclassic-v0228.prefs sets nocdrom true"
    ),
}


class GateFailure(RuntimeError):
    """A measured product failure."""


class Inconclusive(RuntimeError):
    """The runner could not measure; this is not a product pass or failure."""


def log(message: str) -> None:
    print(f"[NC-VOLUMES] {message}", flush=True)


def render_prefs_text(template_text: str, extfs_dir: Path | None) -> str:
    """Return New Classic prefs text, optionally overriding `extfs` for coexistence tests."""
    if extfs_dir is None:
        return template_text
    lines = [
        line for line in template_text.splitlines()
        if not line.lstrip().startswith(("extfs ", "extfs\t")) and line.strip() != "extfs"
    ]
    lines.append(f"extfs {extfs_dir}")
    return "\n".join(lines) + "\n"


def build_boot_command(
    args: argparse.Namespace,
    *,
    probe_dir: Path,
    label: str,
    prefs_path: Path | None = None,
) -> list[str]:
    """Construct the `sheep boot` argv for `newclassic-disk-922`."""
    cmd = [
        str(SHEEP),
        "boot",
        "--profile",
        PROFILE,
        "--timeout",
        str(args.timeout),
        "--label",
        label,
        "--env",
        f"NS_M18_DISK_VOLUME_PROBE_DIR={probe_dir}",
        "--env",
        "NS_UI_AUTH=1",
    ]
    if prefs_path is not None:
        cmd += ["--", "--prefs", str(prefs_path)]
    return mark_test_boot(cmd)


def build_flat_fixture(path: Path, name: str = FLAT_VOLUME, size_mb: int = 16) -> None:
    """Create a bare 512-byte-aligned HFS volume image with `desktopdb=False`."""
    vol = machfs.Volume()
    vol.name = name
    readme = machfs.File()
    readme.data = f"NewClassic #3738 flat fixture {name}\r".encode("mac_roman")
    readme.type = b"TEXT"
    readme.creator = b"ttxt"
    vol["README.TXT"] = readme
    path.write_bytes(vol.write(size_mb * 1024 * 1024, align=512,
                               desktopdb=False, bootable=False))


def host_add_file(image: Path, volume_name: str, filename: str, body: bytes) -> None:
    """Write one file on the host while preserving the HFS volume name."""
    size = image.stat().st_size
    vol = machfs.Volume()
    try:
        vol.read(image.read_bytes())
    except Exception as exc:  # noqa: BLE001
        raise GateFailure(
            f"host could not parse {image.name} during coherence window ({exc!r})"
        ) from exc
    vol.name = volume_name
    entry = machfs.File()
    entry.data = body
    entry.type = b"TEXT"
    entry.creator = b"ttxt"
    vol[filename] = entry
    image.write_bytes(vol.write(size, align=512, desktopdb=False, bootable=False))


def verify_structure(path: Path, tag: str) -> dict[str, object]:
    """Run `hfs_verify` on a flat HFS image after the host-write round trip."""
    report = hfs_verify.verify(str(path), **VERIFY_FLAGS)
    log(f"hfs_verify ({tag}): ok={report.ok} unreadable={report.unreadable} "
        f"violations={len(report.violations)}")
    return report.to_json()


def stage_software_volume(
    work: Path,
    volume_name: str = STAGED_VOLUME,
    cache_dir: Path | None = None,
) -> tuple[Path, Path, str]:
    """Stage an `apm-hfsplus-data` volume via `sheep stage` and return a copy-on-attach clone."""
    source = work / "staged-src"
    source.mkdir(parents=True, exist_ok=True)
    about = source / "ABOUT.TXT"
    about.write_text("NewClassic #3738 staged software volume.\n")
    os.utime(about, (FIXTURE_MTIME, FIXTURE_MTIME))

    cmd = [str(SHEEP), "stage", str(source), "--volume-name", volume_name, "--json"]
    if cache_dir is not None:
        cmd.extend(["--cache-dir", str(cache_dir)])
    completed = subprocess.run(cmd, cwd=REPO, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        raise Inconclusive(
            f"`sheep stage` failed ({completed.returncode}): {completed.stderr.strip()}"
        )
    try:
        staged = json.loads(completed.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError) as exc:
        raise Inconclusive(f"`sheep stage --json` invalid output: {completed.stdout!r}") from exc

    cache_path = Path(staged["path"])
    try:
        info = media.inspect(cache_path)
    except media.MediaError as exc:
        raise Inconclusive(f"staged volume {cache_path} could not be inspected: {exc}") from exc
    if not info.is_data_volume or info.kind != "apm-hfsplus-data" or info.volume != volume_name:
        raise Inconclusive(
            f"unexpected staged volume metadata: kind={info.kind!r} volume={info.volume!r}"
        )

    working = work / "staged-working-copy.dsk"
    shutil.copy2(cache_path, working)
    digest = hashlib.sha256(cache_path.read_bytes()).hexdigest()
    return working, cache_path, digest


def verify_newclassic_arm(log_text: str) -> dict[str, object]:
    """Authenticate that the run booted the New Classic 9.2.2 v02.28 `.Disk` arm cleanly."""
    arches = ARCH_RE.findall(log_text)
    if not arches or arches[-1] != "newclassic":
        raise GateFailure(f"expected architecture=newclassic, saw {arches!r}")
    sysv_match = SYSV_RE.search(log_text)
    if sysv_match is None or sysv_match.group("ver").lower() != "0x0922":
        raise GateFailure("expected [SYSV] osVersion=0x0922 in boot.log")
    if "[PK-SYSV] DSErr[$AF0]=0000 clean" not in log_text:
        raise GateFailure("missing [PK-SYSV] DSErr[$AF0]=0000 clean receipt")
    ii_match = II_DISK_RET_RE.search(log_text)
    if ii_match is None or ii_match.group("installed") != "1":
        raise GateFailure("missing [II-DISK] seam RETURNED installed=1 receipt")
    return {
        "architecture": arches[-1],
        "os_version": sysv_match.group("ver").lower(),
        "disk_refnum": int(ii_match.group("refnum")),
        "dserr_clean": True,
    }


def parse_extfs_mount(log_text: str) -> int | None:
    """Return the ExtFS drive number when ExtFS mounted, else None."""
    if "[EXTFS-NEWWORLD] install mounted" not in log_text:
        return None
    match = EXTFS_MOUNTED_RE.search(log_text)
    return int(match.group("drive")) if match else None


def evaluate_shutdown(ended: str, log_text: str | None) -> str | None:
    """Delegate authentic Shut Down validation to `hle_disk.shutdown_problem`."""
    return hle_disk.shutdown_problem(ended, log_text)


def wait_for_mount(client: rpc.RpcClient, path: str, timeout_s: float = 60.0) -> volumes.VolumeEntry:
    deadline = time.monotonic() + timeout_s
    last: volumes.VolumeEntry | None = None
    while time.monotonic() < deadline:
        entry = volumes.volume_list(client).by_path(path)
        last = entry
        if entry is not None and entry.mount_state == "mounted":
            return entry
        time.sleep(0.25)
    raise GateFailure(f"{path} did not reach mount_state='mounted' within {timeout_s:.0f}s (last={last})")


def request_guest_shutdown(
    proc: subprocess.Popen[str],
    guard: session.LifecycleLeaseGuard,
    boot_log: Path,
    *,
    timeout_s: float = 120.0,
) -> tuple[str, int | None]:
    """Signal SIGUSR1 via the pinned lease guard and wait for authentic Shut Down."""
    tail = shutdown_wait.LogTail(boot_log)
    guard.action(lambda: os.kill(guard.identity.emulator_pid, signal.SIGUSR1), allow_clean_exit=True)
    policy = shutdown_wait.WaitPolicy(base_s=timeout_s, cap_s=max(timeout_s, 180.0))
    wait_res = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(proc),
        read_log=lambda: _safe_tail(guard, tail),
        policy=policy,
    )
    if not wait_res.timed_out:
        return "guest-shutdown", wait_res.exit_code
    return wait_res.error_text(), wait_res.exit_code


def _safe_tail(guard: session.LifecycleLeaseGuard, tail: shutdown_wait.LogTail) -> str:
    try:
        guard.verify(require_live=False)
    except session.LifecycleLeaseError:
        return ""
    return tail.read()


def run_once(
    args: argparse.Namespace,
    artifact_dir: Path,
    *,
    artifact_root: Path | None,
) -> int:
    result: dict[str, object] = {
        "schema_version": 1,
        "profile": PROFILE,
        "verdict": "INCONCLUSIVE",
        "out_of_scope": OUT_OF_SCOPE,
    }
    proc: subprocess.Popen[str] | None = None
    reader: session.OutputReader | None = None
    guard: session.LifecycleLeaseGuard | None = None
    run_dir: Path | None = None
    ended = "not-started"
    code = 4

    try:
        if not args.binary.exists():
            raise Inconclusive(f"no emulator binary at {args.binary}; run `make build`")

        flat_img = artifact_dir / "flat_nc3738a.img"
        build_flat_fixture(flat_img, FLAT_VOLUME, size_mb=16)

        staged_img, staged_cache, staged_digest = stage_software_volume(
            artifact_dir, STAGED_VOLUME, cache_dir=args.stage_cache_dir
        )

        probe_dir = artifact_dir / "probe"
        probe_dir.mkdir(parents=True, exist_ok=True)

        extfs_dir: Path | None = None
        if args.extfs is not None:
            extfs_dir = args.extfs.resolve()
            extfs_dir.mkdir(parents=True, exist_ok=True)
        elif args.check_extfs:
            extfs_dir = artifact_dir / "extfs_shared"
            extfs_dir.mkdir(parents=True, exist_ok=True)
        if extfs_dir is not None:
            (extfs_dir / EXTFS_HOST_FILE).write_text("host-seeded-extfs-3738\n")

        prefs_path: Path | None = None
        if extfs_dir is not None:
            prefs_path = artifact_dir / "newclassic-volumes.prefs"
            prefs_path.write_text(render_prefs_text(PREFS_TEMPLATE.read_text(), extfs_dir))

        label = f"nc3738-volumes-{os.getpid()}"
        cmd = build_boot_command(args, probe_dir=probe_dir, label=label, prefs_path=prefs_path)
        expected_binary = args.binary.expanduser().resolve()
        invocation_start = int(time.time())
        log(f"launching: {' '.join(cmd)}")
        proc = subprocess.Popen(
            cmd,
            cwd=REPO,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            env={**os.environ, "NS_SLOT_BINARY": str(expected_binary)},
        )
        reader = session.OutputReader(proc)
        identity = session.wait_for_lifecycle_lease(
            proc,
            invocation_start=invocation_start,
            expected_binary=expected_binary,
            expected_label=label,
            timeout=60.0,
        )
        guard = session.LifecycleLeaseGuard(identity, proc.pid, invocation_start, expected_binary, label)
        run_dir = identity.run_dir
        boot_log = run_dir / "boot.log"
        result["run_dir"] = str(run_dir)
        result["lease"] = identity.to_dict()

        text, ready_t = session.wait_for_text(boot_log, READY_MARKER, 180.0, proc, guard=guard)
        if ready_t is None:
            raise GateFailure("boot never reached [READY] desktop settled")
        _, dserr_t = session.wait_for_text(boot_log, "[PK-SYSV] DSErr[$AF0]=0000 clean", 30.0, proc, guard=guard)
        if dserr_t is None:
            raise GateFailure("boot did not emit [PK-SYSV] DSErr[$AF0]=0000 clean")

        text = guard.read_text(boot_log)
        result["arm"] = verify_newclassic_arm(text)
        socket_path = rpc.socket_path_from_log(text)
        if socket_path is None:
            raise Inconclusive("boot.log never announced an [RPC] socket path")

        probe = disk_probe.GuestProbe(probe_dir)
        probe.ping(timeout=60.0)

        with rpc.RpcClient.connect(socket_path, timeout=30.0) as client:
            vl0 = volumes.volume_list(client)
            if not vl0.driver_open or not vl0.volumes:
                raise GateFailure(f"unexpected initial volume_list: {vl0}")
            boot_entry = vl0.volumes[0]
            if not boot_entry.mounted:
                raise GateFailure(f"boot volume not mounted in volume_list: {boot_entry}")

            reattach_boot = volumes.attach(client, boot_entry.path, read_only=False)
            if reattach_boot.outcome != volumes.OUTCOME_ALREADY:
                raise GateFailure(f"re-attaching boot disk did not return already: {reattach_boot}")
            detach_boot = volumes.detach(client, boot_entry.path)
            if detach_boot.outcome != volumes.OUTCOME_BUSY or detach_boot.os_err != volumes.FBSY_ERR:
                raise GateFailure(f"detaching boot disk was not refused-busy -47: {detach_boot}")

            att_flat = volumes.attach(client, str(flat_img), read_only=False)
            if not att_flat.ok or att_flat.drive == boot_entry.drive:
                raise GateFailure(f"flat volume attach failed or collided with boot drive: {att_flat}")
            ent_flat = wait_for_mount(client, str(flat_img))
            drive_flat = ent_flat.drive

            list1 = probe.list_volume(drive_flat)
            if "README.TXT" not in list1.names():
                raise GateFailure(f"flat fixture missing README.TXT: {list1.body}")
            wr1 = probe.write_file(drive_flat, GUEST_FLAT_FILE, b"hello-newclassic-3738")
            if wr1.field("write_err") != "0" or wr1.field("close_err") != "0":
                raise GateFailure(f"guest flat write failed: {wr1.body}")
            st1 = probe.stat(drive_flat, GUEST_FLAT_FILE)
            if st1.field("err") != "0" or int(st1.field("lglen") or 0) != 21:
                raise GateFailure(f"guest flat stat failed: {st1.body}")

            held = probe.hold(drive_flat, GUEST_FLAT_FILE)
            if held.field("open_err") != "0":
                raise Inconclusive(f"could not hold {GUEST_FLAT_FILE} open: {held.body}")
            busy = volumes.window_open(client, str(flat_img))
            if not busy.busy or busy.os_err != volumes.FBSY_ERR:
                raise GateFailure(f"B1 window_open while held did not return -47: {busy}")
            rel = probe.release()
            if rel.field("close_err") != "0":
                raise GateFailure(f"probe.release failed: {rel.body}")

            wopen = volumes.window_open(client, str(flat_img))
            if not wopen.ok or not wopen.was_mounted:
                raise GateFailure(f"window_open after release failed: {wopen}")
            host_add_file(flat_img, FLAT_VOLUME, HOST_FILE, HOST_BODY)
            wclose = volumes.window_close(client, str(flat_img))
            if not wclose.ok:
                raise GateFailure(f"window_close failed: {wclose}")
            ent_flat = wait_for_mount(client, str(flat_img))
            list2 = probe.list_volume(ent_flat.drive)
            if HOST_FILE not in list2.names():
                raise GateFailure(f"guest did not see host file {HOST_FILE}: {list2.body}")
            st_host = probe.stat(ent_flat.drive, HOST_FILE)
            if st_host.field("err") != "0" or int(st_host.field("lglen") or 0) != len(HOST_BODY):
                raise GateFailure(f"guest stat on {HOST_FILE} failed: {st_host.body}")

            structure = verify_structure(flat_img, "flat-after-roundtrip")
            if not structure["ok"]:
                raise GateFailure(f"flat image failed hfs_verify: {structure['violations'][:5]}")

            det_flat = volumes.detach(client, str(flat_img))
            if not det_flat.ok or volumes.volume_list(client).by_path(str(flat_img)) is not None:
                raise GateFailure(f"flat detach failed: {det_flat}")

            if extfs_dir is not None:
                extfs_drive = parse_extfs_mount(guard.read_text(boot_log))
                if extfs_drive is None:
                    raise GateFailure("ExtFS coexistence requested, but [EXTFS] did not mount")
                # Use stat (PBHGetFInfo by name, ioFDirIndex=0) rather than list_volume:
                # shared/extfs.cpp:1708 returns fnfErr on directories at ioFDirIndex>=1,
                # so Desktop Folder/Trash stops indexed root enumeration early.
                ext_host_st = probe.stat(extfs_drive, EXTFS_HOST_FILE)
                if ext_host_st.field("err") != "0" or int(ext_host_st.field("lglen") or 0) != len(
                    "host-seeded-extfs-3738\n"
                ):
                    raise GateFailure(
                        f"ExtFS stat missing seeded {EXTFS_HOST_FILE}: {ext_host_st.body}"
                    )
                ext_wr = probe.write_file(extfs_drive, EXTFS_GUEST_FILE, b"extfs-coexist-3738")
                if ext_wr.field("write_err") != "0" or ext_wr.field("close_err") != "0":
                    raise GateFailure(f"ExtFS guest write failed: {ext_wr.body}")
                ext_guest_st = probe.stat(extfs_drive, EXTFS_GUEST_FILE)
                if ext_guest_st.field("err") != "0" or int(ext_guest_st.field("lglen") or 0) != 18:
                    raise GateFailure(
                        f"ExtFS stat missing guest-written {EXTFS_GUEST_FILE}: {ext_guest_st.body}"
                    )
                host_ext_written = extfs_dir / EXTFS_GUEST_FILE
                if not host_ext_written.is_file() or host_ext_written.read_bytes() != b"extfs-coexist-3738":
                    raise GateFailure(
                        f"ExtFS host file {EXTFS_GUEST_FILE} missing or mismatched after write"
                    )
                result["extfs_coexistence"] = {"drive": extfs_drive, "ok": True}

            att_apm = volumes.attach(client, str(staged_img), read_only=False)
            if not att_apm.ok:
                raise GateFailure(f"staged APM attach failed: {att_apm}")
            ent_apm = wait_for_mount(client, str(staged_img))
            if ent_apm.volume_name != STAGED_VOLUME:
                raise GateFailure(f"staged APM mounted as {ent_apm.volume_name!r}, expected {STAGED_VOLUME!r}")
            apm_list = probe.list_volume(ent_apm.drive)
            if "ABOUT.TXT" not in apm_list.names():
                raise GateFailure(f"staged APM missing ABOUT.TXT: {apm_list.body}")
            apm_wr = probe.write_file(ent_apm.drive, GUEST_SW_FILE, b"staged-apm-write-3738")
            if apm_wr.field("write_err") != "0" or apm_wr.field("close_err") != "0":
                raise GateFailure(f"staged APM guest write failed: {apm_wr.body}")
            apm_st = probe.stat(ent_apm.drive, GUEST_SW_FILE)
            if apm_st.field("err") != "0" or int(apm_st.field("lglen") or 0) != 21:
                raise GateFailure(f"staged APM stat failed: {apm_st.body}")

            if hashlib.sha256(staged_cache.read_bytes()).hexdigest() != staged_digest:
                raise GateFailure("staged cache image was mutated during guest write (copy-on-attach violated)")

            ended, exit_code = request_guest_shutdown(proc, guard, boot_log, timeout_s=120.0)
            result["shutdown_exit_code"] = exit_code
            reader.thread.join(timeout=5.0)
            if exit_code != 0:
                raise GateFailure(f"authentic shutdown returned exit_code={exit_code} ({ended})")

        result["verdict"] = "PASS"
        code = 0
    except session.LifecycleLeaseError as exc:
        result["verdict"] = "INCONCLUSIVE"
        result["reason"] = f"lifecycle lease refusal: {exc}"
        log(f"INCONCLUSIVE: {result['reason']}")
        code = 4
    except GateFailure as exc:
        result["verdict"] = "FAIL"
        result["reason"] = str(exc)
        log(f"FAIL: {exc}")
        code = 1
    except Inconclusive as exc:
        result["verdict"] = "INCONCLUSIVE"
        result["reason"] = str(exc)
        log(f"INCONCLUSIVE: {exc}")
        code = 4
    finally:
        if proc is not None and proc.poll() is None:
            if guard is None:
                session.stop_unbound_relay(proc, reader)
            else:
                try:
                    guard.action(lambda: os.kill(guard.identity.emulator_pid, signal.SIGTERM),
                                 allow_clean_exit=True)
                    proc.wait(timeout=20.0)
                except (session.LifecycleLeaseError, subprocess.TimeoutExpired):
                    pass
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=10.0)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=5.0)

        boot_log_path = run_dir / "boot.log" if run_dir is not None else None
        final_text = (boot_log_path.read_text(errors="replace")
                      if boot_log_path is not None and boot_log_path.is_file() else None)
        if final_text is not None:
            result["bootLogReceipts"] = fast_path.receipts(final_text, runner="newclassic-volumes")
            result["shutdown_receipts"] = hle_disk.shutdown_receipts(final_text)
            fatals = hle_disk.fatal_count(final_text)
            result["fatal_count"] = fatals
            if fatals and result["verdict"] == "PASS":
                result["verdict"] = "INCONCLUSIVE"
                result["reason"] = f"boot hit {fatals} '{hle_disk.FATAL_MARKER}'"
                code = 4
        shutdown_err = evaluate_shutdown(ended, final_text)
        if shutdown_err is not None and result["verdict"] == "PASS":
            result["verdict"] = "FAIL"
            result["reason"] = f"unauthenticated shutdown: {shutdown_err}"
            code = 1

        if run_dir is not None:
            for name in ("boot.log", "prefs", "launch"):
                src = run_dir / name
                if src.is_file():
                    shutil.copy2(src, artifact_dir / name)

        (artifact_dir / "result.json").write_text(
            json.dumps(result, indent=2, sort_keys=True, default=str) + "\n"
        )
        log(f"verdict={result['verdict']} ended={ended} artifacts={artifact_dir}")
        if artifact_root is not None and result["verdict"] == "PASS" and not disk.keep_artifacts_requested():
            disk.cleanup_artifact_dir(artifact_dir, artifact_root)
    return code


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path,
                        default=SHEEPSHAVER / "src/Unix/SheepShaver",
                        help="Emulator binary path")
    parser.add_argument("--timeout", type=int, default=240,
                        help="Slot boot timeout in seconds (default: 240)")
    parser.add_argument("--artifact-dir", type=Path, default=None,
                        help="Keep run artifacts in this explicit directory")
    parser.add_argument("--stage-cache-dir", type=Path, default=None,
                        help="Override `sheep stage` cache directory")
    extfs_group = parser.add_mutually_exclusive_group()
    extfs_group.add_argument("--extfs", type=Path, default=None,
                             help="Mount this directory as ExtFS alongside runtime .Disk volumes")
    extfs_group.add_argument("--check-extfs", action="store_true",
                             help="Create a temporary ExtFS directory and verify coexistence")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.artifact_dir is not None:
        artifact_dir = args.artifact_dir.resolve()
        artifact_dir.mkdir(parents=True, exist_ok=True)
        artifact_root = None
    else:
        disk.prune_orphan_artifact_dirs(ARTIFACT_ROOT, ARTIFACT_MAX_AGE_HOURS)
        artifact_dir = disk.allocate_artifact_dir(ARTIFACT_ROOT)
        artifact_root = ARTIFACT_ROOT
    return run_once(args, artifact_dir, artifact_root=artifact_root)


if __name__ == "__main__":
    raise SystemExit(main())
