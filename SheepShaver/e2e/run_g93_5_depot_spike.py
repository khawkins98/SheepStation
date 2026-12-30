#!/usr/bin/env python3
"""Spike 3 (G93-5, #366): Concurrent immutable depot coexistence with ATA and Work volumes.

Exercises the empirical coexistence contract on private clones of
`macos922-import-source.dsk` (`newworld-native-product-v0228`, ROM `v02.28`,
Coherent Memory VM-on, `NS_MACHINE_CAPABILITY=enhanced`, zero `kpx_cpu/` edits):

  Topology:
    - ATA master occupied (bootable Mac OS 9.2.2 system disk)
    - ATAPI slave occupied (Mac OS 9.2.2 universal optical ISO inserted at runtime)
    - Work volume mounted (`WorkDisk` writable HFS+ via `.Disk`, slot 0)
    - ExtFS toggled both ON (`extfs-on` arm) and OFF (`extfs-off` arm)

  Lifecycle checks per arm:
    1. Attach immutable read-only depot (`Sheep Depot-<sha256>.dsk`, 16 MiB + 32 KiB
       APM+HFS matching `guest_services::read_depot`) via `.Disk` (`read_only=True`).
    2. Read known data and resource forks from the depot inside the guest
       (`SheepBatchImage` PEF data fork + resource fork launch from Finder, plus
       `GuestProbe` `list`/`stat` on `DEPOTDATA.TXT`, `DEPOTFORK`, and `SheepBatchImage`),
       confirming ATA master+slave, Work, and ExtFS (when ON) stay healthy.
    3. Refuse writes to the immutable depot (`PBCreate`/`PBHCreate`/`PBHDelete`/
       `PBHOpenDF(fsRdWrPerm)` return `-44` `wPrErr`); host depot SHA-256 stays
       byte-identical.
    4. Refuse busy detach (`refused-busy` / `-47` `fBsyErr`) while `SheepBatchImage`
       holds its resource fork open on the depot, refuse snapshot suspend while the
       depot is attached, then quit `SheepBatchImage` and cleanly detach once idle.
    5. Repeat across authentic guest `Special -> Restart`:
       - Clean Restart after depot detach -> re-attach in Gen-2 -> read forks,
         refuse write, refuse busy detach, detach once idle.
       - Unexpected Restart while depot IS attached (Gen-2 -> Gen-3) -> verify
         read-only preservation, write refusal, and clean detach in Gen-3.
    6. Work-only snapshot save after depot detach + separate Work-only restore boot
       (`restore` arm) verifying `WorkDisk` survives and no depot leaks.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict, dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any

import machfs

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS, TOOLS / "core", TOOLS / "diagnostics"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import apm  # noqa: E402
from sheeplib import dumps as sheeplib_dumps  # noqa: E402
from sse2e import (  # noqa: E402
    disk_probe,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    guest_software_update as gsu,
    hilite,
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
from sse2e.driver import UiDriver  # noqa: E402
from run_sheepstation_w3_qualification import rpc_save_snapshot  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"  # Thu 2026-12-03 00:37:09
NATIVE_HFSPLUS = TOOLS / "core" / "native-hfsplus.py"
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"

DEPOT_MIB = 16
DEPOT_WRAP_BYTES = 32768
DEPOT_TOTAL_BYTES = DEPOT_MIB * 1024 * 1024 + DEPOT_WRAP_BYTES
DEPOT_VOLUME_NAME = "Sheep Depot"
DEPOT_DATA_FILENAME = "DEPOTDATA.TXT"
DEPOT_DATA_PAYLOAD = b"SheepStation immutable depot data fork witness.\r"
DEPOT_FORK_FILENAME = "DEPOTFORK"
DEPOT_FORK_DATA = b"Two-fork depot document data fork payload.\r"
DEPOT_FORK_STR = b"\x22Two-fork depot resource payload!"

_DQE_RE = re.compile(r"dqe#\d+\s+drive=(\d+)\s+refnum=(-\d+)\s+inPlace=(\d+)\s+blocks=(\d+)")
_VCB_RE = re.compile(r"vcb#\d+\s+drive=(\d+)\s+refnum=(-\d+)\s+sig=(0x[0-9a-fA-F]+)\s+name='([^']*)'")
_EXTFS_MOUNTED_RE = re.compile(r"\[EXTFS\] mounted drive=(?P<drive>-?\d+) fsid=\d+ volume='Unix'")


@dataclass(frozen=True)
class QueueEntry:
    drive: int
    refnum: int
    in_place: int | None = None
    blocks: int | None = None
    sig: str = ""
    name: str = ""


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        while chunk := fp.read(256 * 1024):
            h.update(chunk)
    return h.hexdigest()


def _resolve_asset(asset_name: str, explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    res = subprocess.run(
        [str(TOOLS / "sheep"), "resolve", asset_name],
        cwd=REPO,
        capture_output=True,
        text=True,
        check=True,
    )
    resolved = Path(res.stdout.strip().splitlines()[-1]).expanduser().resolve(strict=True)
    return resolved


def _resolve_optical(explicit: Path | None) -> Path:
    return _resolve_asset("iso-922", explicit)


def _discover_app_bin(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    candidates = [
        sheeplib_dumps.dumps_root()
        / "os93-beta1-20261230"
        / "g93-2-batch-image"
        / "app-build"
        / "SheepBatchImage.bin",
    ]
    cache_root = Path.home() / "Library" / "Caches" / "SheepStation" / "guest-apps"
    if cache_root.is_dir():
        candidates.extend(sorted(cache_root.glob("*/GuestSystemReport.bin"), reverse=True))
        candidates.extend(sorted(cache_root.glob("*/DesktopSetup.bin"), reverse=True))
    for cand in candidates:
        if cand.is_file():
            return cand.resolve(strict=True)
    raise FileNotFoundError(
        "No MacBinary guest app found for depot testing; pass --app-bin PATH"
    )


def build_minimal_resource_fork(entries: list[tuple[bytes, int, bytes]]) -> bytes:
    """Build a valid Classic Mac Resource Manager fork bytes blob.

    Each entry is `(res_type_4bytes, res_id_i16, payload_bytes)`.
    """
    if not entries:
        raise ValueError("at least one resource entry is required")
    by_type: dict[bytes, list[tuple[int, bytes]]] = {}
    for rtype, rid, payload in entries:
        if len(rtype) != 4:
            raise ValueError(f"resource type must be 4 bytes, got {rtype!r}")
        by_type.setdefault(rtype, []).append((rid, payload))

    data_buf = bytearray()
    data_offsets: dict[tuple[bytes, int], int] = {}
    for rtype, items in by_type.items():
        for rid, payload in items:
            data_offsets[(rtype, rid)] = len(data_buf)
            data_buf.extend(struct.pack(">I", len(payload)))
            data_buf.extend(payload)

    data_offset = 256
    map_offset = data_offset + len(data_buf)

    type_list_offset = 28  # from start of resource map
    num_types_minus_1 = len(by_type) - 1
    ref_list_cursor = 2 + len(by_type) * 8

    type_list_bytes = bytearray(struct.pack(">H", num_types_minus_1))
    ref_lists_bytes = bytearray()

    for rtype, items in by_type.items():
        type_list_bytes.extend(struct.pack(">4sHH", rtype, len(items) - 1, ref_list_cursor))
        for rid, _payload in items:
            d_off = data_offsets[(rtype, rid)]
            ref_lists_bytes.extend(struct.pack(">hhII", rid, -1, d_off & 0x00FFFFFF, 0))
            ref_list_cursor += 12

    name_list_offset = type_list_offset + len(type_list_bytes) + len(ref_lists_bytes)
    map_len = name_list_offset

    header = bytearray(256)
    struct.pack_into(">IIII", header, 0, data_offset, map_offset, len(data_buf), map_len)

    map_hdr = bytearray(28)
    struct.pack_into(">IIHHHH", map_hdr, 0, 0, 0, 0, 0, type_list_offset, name_list_offset)

    return bytes(header) + bytes(data_buf) + bytes(map_hdr) + bytes(type_list_bytes) + bytes(ref_lists_bytes)


def _macbinary_crc16(header_124: bytes) -> int:
    crc = 0
    for b in header_124:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def _macbinary_forks(blob: bytes) -> tuple[bytes, bytes]:
    if len(blob) < 128 or blob[0] != 0 or blob[74] != 0 or blob[82] != 0 or any(blob[120:122]):
        raise ValueError("invalid MacBinary header")
    if blob[122] >= 129:
        if struct.unpack_from(">H", blob, 124)[0] != _macbinary_crc16(blob[:124]):
            raise ValueError("MacBinary II CRC mismatch")
    dlen, rlen = struct.unpack_from(">II", blob, 83)
    dpad = ((dlen + 127) // 128) * 128
    rstart = 128 + dpad
    if rstart + rlen > len(blob):
        raise ValueError("truncated MacBinary II payload")
    return blob[128 : 128 + dlen], blob[rstart : rstart + rlen]


def build_macbinary_two_fork(
    name: str,
    *,
    ftype: bytes,
    creator: bytes,
    data_fork: bytes,
    rsrc_fork: bytes,
    fd_flags: int = 0,
) -> bytes:
    """Encode one MacBinary II blob preserving both data and resource forks."""
    name_bytes = name.encode("mac_roman")
    if not (1 <= len(name_bytes) <= 63) or len(ftype) != 4 or len(creator) != 4:
        raise ValueError("invalid MacBinary name/type/creator")
    hdr = bytearray(128)
    hdr[0] = 0
    hdr[1] = len(name_bytes)
    hdr[2 : 2 + len(name_bytes)] = name_bytes
    hdr[65:69] = ftype
    hdr[69:73] = creator
    hdr[73] = (fd_flags >> 8) & 0xFF
    struct.pack_into(">II", hdr, 83, len(data_fork), len(rsrc_fork))
    struct.pack_into(">II", hdr, 91, 3000000000, 3000000000)
    hdr[101] = fd_flags & 0xFF
    hdr[122] = 129
    hdr[123] = 129
    struct.pack_into(">H", hdr, 124, _macbinary_crc16(bytes(hdr[:124])))

    def pad128(blob: bytes) -> bytes:
        rem = len(blob) % 128
        return blob if rem == 0 else blob + b"\x00" * (128 - rem)

    return bytes(hdr) + pad128(data_fork) + pad128(rsrc_fork)


def verify_depot_header(blob: bytes) -> dict[str, Any]:
    """Verify `SheepStation/core/src/guest_services.rs::read_depot` invariants."""
    if len(blob) != DEPOT_TOTAL_BYTES:
        raise ValueError(f"Depot size {len(blob)} != {DEPOT_TOTAL_BYTES}")
    if blob[0:2] != b"ER":
        raise ValueError("Depot missing APM DDM 'ER' signature")
    if blob[512:514] != b"PM":
        raise ValueError("Depot missing APM 'PM' signature")
    if blob[560:569] != b"Apple_HFS":
        raise ValueError("Depot partition 1 is not Apple_HFS")
    if blob[33792:33794] != b"BD":
        raise ValueError("Depot missing HFS 'BD' MDB signature at 33792")
    if blob[33828:33840] != b"\x0bSheep Depot":
        raise ValueError(f"Depot HFS volume name mismatch: {blob[33828:33840]!r}")
    return {
        "bytes": len(blob),
        "sha256": _sha256_bytes(blob),
        "volume_name": DEPOT_VOLUME_NAME,
    }


def build_depot_image(out_dir: Path, app_bin: Path) -> dict[str, Any]:
    """Create an immutable `Sheep Depot-<sha256>.dsk` APM+HFS image without mounting."""
    for tool in ("hformat", "hcopy", "hattrib", "hls", "humount"):
        if not shutil.which(tool):
            raise RuntimeError(f"{tool} not found; brew install hfsutils")

    out_dir.mkdir(parents=True, exist_ok=True)
    app_mb = app_bin.read_bytes()
    app_name = app_bin.stem
    app_data, app_rsrc = _macbinary_forks(app_mb)
    twofork_rsrc = build_minimal_resource_fork([(b"STR ", 128, DEPOT_FORK_STR)])
    twofork_mb = build_macbinary_two_fork(
        DEPOT_FORK_FILENAME,
        ftype=b"TEXT",
        creator=b"ttxt",
        data_fork=DEPOT_FORK_DATA,
        rsrc_fork=twofork_rsrc,
    )

    with tempfile.TemporaryDirectory(prefix="g93-5-depot-build-") as tmp:
        t = Path(tmp)
        env = dict(os.environ, HOME=str(t))
        raw_hfs = t / "depot_hfs.img"
        with raw_hfs.open("wb") as fp:
            fp.truncate(DEPOT_MIB * 1024 * 1024)
        subprocess.run(["hformat", "-l", DEPOT_VOLUME_NAME, str(raw_hfs)], env=env, check=True)

        data_src = t / DEPOT_DATA_FILENAME
        data_src.write_bytes(DEPOT_DATA_PAYLOAD)
        subprocess.run(["hcopy", "-r", str(data_src), f":{DEPOT_DATA_FILENAME}"], env=env, check=True)
        subprocess.run(["hattrib", "-t", "TEXT", "-c", "ttxt", f":{DEPOT_DATA_FILENAME}"], env=env, check=True)

        fork_src = t / f"{DEPOT_FORK_FILENAME}.bin"
        fork_src.write_bytes(twofork_mb)
        subprocess.run(["hcopy", "-m", str(fork_src), f":{DEPOT_FORK_FILENAME}"], env=env, check=True)

        app_src = t / app_bin.name
        app_src.write_bytes(app_mb)
        subprocess.run(["hcopy", "-m", str(app_src), f":{app_name}"], env=env, check=True)

        hls_out = subprocess.run(["hls", "-l"], env=env, check=True, capture_output=True, text=True).stdout
        subprocess.run(["humount"], env=env, check=True)

        disc_bytes = apm.wrap_hfs_data_only(raw_hfs.read_bytes(), name=DEPOT_VOLUME_NAME.encode("mac_roman"))

    hdr_info = verify_depot_header(disc_bytes)
    vol = machfs.Volume()
    vol.read(disc_bytes[DEPOT_WRAP_BYTES:])
    if vol[DEPOT_DATA_FILENAME].data != DEPOT_DATA_PAYLOAD:
        raise AssertionError("Depot data file mismatch in machfs check")
    if vol[DEPOT_FORK_FILENAME].data != DEPOT_FORK_DATA:
        raise AssertionError("Depot two-fork data mismatch in machfs check")
    if vol[DEPOT_FORK_FILENAME].rsrc != twofork_rsrc:
        raise AssertionError("Depot two-fork resource mismatch in machfs check")
    if vol[app_name].data != app_data:
        raise AssertionError("Depot app data fork mismatch in machfs check")
    if vol[app_name].rsrc != app_rsrc:
        raise AssertionError("Depot app resource fork mismatch in machfs check")

    depot_path = out_dir / f"Sheep Depot-{hdr_info['sha256']}.dsk"
    depot_path.write_bytes(disc_bytes)
    # Keep host mode 0644 intentionally so immutability relies on `.Disk` read_only=True,
    # rather than masking a missing read_only check behind host file permissions.
    depot_path.chmod(0o644)

    return {
        **hdr_info,
        "path": str(depot_path),
        "hls": hls_out.strip(),
        "app_name": app_name,
        "app_data_len": len(app_data),
        "app_data_sha256": _sha256_bytes(app_data),
        "app_rsrc_len": len(app_rsrc),
        "app_rsrc_sha256": _sha256_bytes(app_rsrc),
        "data_file_name": DEPOT_DATA_FILENAME,
        "data_file_len": len(DEPOT_DATA_PAYLOAD),
        "twofork_name": DEPOT_FORK_FILENAME,
        "twofork_data_len": len(DEPOT_FORK_DATA),
        "twofork_rsrc_len": len(twofork_rsrc),
    }


def parse_dump_queues(log_text: str, tag: str) -> tuple[list[QueueEntry], list[QueueEntry]]:
    prefix = f"[DISK-CLASSIC] {tag} "
    dqes: list[QueueEntry] = []
    vcbs: list[QueueEntry] = []
    for line in log_text.splitlines():
        idx = line.find(prefix)
        if idx < 0:
            continue
        tail = line[idx + len(prefix) :]
        dm = _DQE_RE.match(tail)
        if dm:
            dqes.append(
                QueueEntry(
                    drive=int(dm.group(1)),
                    refnum=int(dm.group(2)),
                    in_place=int(dm.group(3)),
                    blocks=int(dm.group(4)),
                )
            )
            continue
        vm = _VCB_RE.match(tail)
        if vm:
            vcbs.append(
                QueueEntry(
                    drive=int(vm.group(1)),
                    refnum=int(vm.group(2)),
                    sig=vm.group(3),
                    name=vm.group(4),
                )
            )
    return dqes, vcbs


def verify_coexistence_queues(
    vcbs: list[QueueEntry],
    dqes: list[QueueEntry],
    *,
    work_drive: int,
    work_name: str,
    depot_drive: int | None,
    depot_name: str = DEPOT_VOLUME_NAME,
    cd_name_prefix: str = "Mac OS 9.2.2",
    expect_extfs: bool,
) -> dict[str, Any]:
    """Assert simultaneous distinct VCBs/DQEs across ATA master, ATAPI slave, Work, Depot, ExtFS."""
    by_drive = {v.drive: v for v in vcbs}
    dqe_by_drive = {d.drive: d for d in dqes}

    if expect_extfs:
        if 1 not in by_drive or by_drive[1].refnum != -63:
            raise AssertionError(f"Expected ExtFS on drive 1 (-63), got {vcbs}")
    else:
        if any(v.drive == 1 and v.refnum == -63 for v in vcbs):
            raise AssertionError(f"Unexpected ExtFS drive 1 (-63) when ExtFS OFF: {vcbs}")

    known = {work_drive}
    if expect_extfs:
        known.add(1)
    if depot_drive is not None:
        known.add(depot_drive)

    work_vcb = by_drive.get(work_drive)
    if work_vcb is None or work_vcb.name != work_name or work_vcb.refnum > -95:
        raise AssertionError(f"Work VCB invalid on drive {work_drive}: {work_vcb} in {vcbs}")
    work_dqe = dqe_by_drive.get(work_drive)
    if work_dqe is None or work_dqe.in_place != 8:
        raise AssertionError(f"Work DQE invalid on drive {work_drive}: {work_dqe}")

    if depot_drive is not None:
        depot_vcb = by_drive.get(depot_drive)
        if depot_vcb is None or depot_vcb.name != depot_name or depot_vcb.refnum > -95:
            raise AssertionError(f"Depot VCB invalid on drive {depot_drive}: {depot_vcb} in {vcbs}")
        depot_dqe = dqe_by_drive.get(depot_drive)
        if depot_dqe is None or depot_dqe.in_place != 8:
            raise AssertionError(f"Depot DQE invalid on drive {depot_drive}: {depot_dqe}")

    cd_vcbs = [v for v in vcbs if v.drive not in known and v.name.startswith(cd_name_prefix)]
    if len(cd_vcbs) != 1:
        raise AssertionError(f"Expected 1 ATAPI CD VCB starting with {cd_name_prefix!r}, got {vcbs}")
    cd_vcb = cd_vcbs[0]
    known.add(cd_vcb.drive)

    ata_vcbs = [v for v in vcbs if v.drive not in known]
    if len(ata_vcbs) != 1:
        raise AssertionError(f"Expected 1 ATA master boot VCB, got {ata_vcbs} in {vcbs}")
    ata_vcb = ata_vcbs[0]

    expected_count = 3 + (1 if expect_extfs else 0) + (1 if depot_drive is not None else 0)
    if len(vcbs) != expected_count:
        raise AssertionError(f"Expected {expected_count} VCBs, got {len(vcbs)}: {vcbs}")

    out: dict[str, Any] = {
        "ata_master": asdict(ata_vcb),
        "atapi_slave": asdict(cd_vcb),
        "work": asdict(work_vcb),
        "extfs": asdict(by_drive[1]) if expect_extfs else None,
        "depot": asdict(by_drive[depot_drive]) if depot_drive is not None else None,
    }
    return out


def _dump_queues(
    probe: disk_probe.GuestProbe,
    guest: session.GuestSession,
    tag: str,
    *,
    epoch_only: bool = True,
) -> tuple[list[QueueEntry], list[QueueEntry]]:
    reply = probe.dump_queues(tag)
    marker = f"[DISK-PROBE] {reply.seq} queues dumped"
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        text = guest.current_log_slice() if epoch_only else guest.log_text()
        if marker in text:
            return parse_dump_queues(text, tag)
        guest.verify(require_live=True)
        time.sleep(0.1)
    raise TimeoutError(f"dump_queues({tag!r}) missed {marker!r}")


def _wait_for_log_slice_marker(
    guest: session.GuestSession,
    marker: str,
    *,
    timeout_s: float = 180.0,
) -> str:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        guest.verify(require_live=True)
        text = guest.current_log_slice()
        if marker in text:
            return text
        time.sleep(0.25)
    raise TimeoutError(f"Timed out waiting for {marker!r} in current epoch log")


def _wait_for_mount(client: rpc.RpcClient, path: str, timeout_s: float = 45.0) -> rpc.VolumeEntry:
    deadline = time.monotonic() + timeout_s
    last: rpc.VolumeEntry | None = None
    while time.monotonic() < deadline:
        entry = volumes.volume_list(client).by_path(path)
        last = entry
        if entry is not None and entry.mount_state == "mounted":
            return entry
        time.sleep(0.25)
    raise RuntimeError(f"Volume {path} did not reach mount_state='mounted' (last={last})")


def _assert_guest_rw(
    probe: disk_probe.GuestProbe,
    drive: int,
    filename: str,
    payload: bytes,
    *,
    check_listing: bool = True,
) -> dict[str, Any]:
    w = probe.write_file(drive, filename, payload)
    if w.field("create_err") not in ("0", "-48") or w.field("write_err") != "0" or w.field("close_err") != "0":
        raise AssertionError(f"Expected R/W write ok on drive {drive} {filename!r}, got {w.body}")
    st = probe.stat(drive, filename)
    if st.field("err") != "0" or st.field("lglen") != str(len(payload)):
        raise AssertionError(f"Stat mismatch on drive {drive} {filename!r}: {st.body}")
    res: dict[str, Any] = {"write": w.body, "stat": st.body}
    if check_listing:
        lst = probe.list_volume(drive)
        if filename not in lst.names():
            raise AssertionError(f"{filename!r} absent from drive {drive} listing: {lst.names()}")
    return res


def _assert_depot_write_refusals(
    probe: disk_probe.GuestProbe,
    rpc_client: rpc.RpcClient,
    depot_drive: int,
    depot_path: Path,
    expected_sha256: str,
) -> dict[str, Any]:
    """Verify guest write/create/delete fail with wPrErr (-44), DF hold triggers busy detach, and host SHA-256 is intact."""
    wr = probe.write_file(depot_drive, "WRFAIL.TXT", b"immutable")
    if wr.field("create_err") != "-44":
        raise AssertionError(f"Expected wPrErr (-44) on depot write_file, got {wr.body}")
    cr = probe.create_file(depot_drive, "CRFAIL.TXT")
    if cr.field("create_err") != "-44":
        raise AssertionError(f"Expected wPrErr (-44) on depot create_file, got {cr.body}")
    dl = probe.delete_file(depot_drive, DEPOT_DATA_FILENAME)
    if dl.field("delete_err") != "-44":
        raise AssertionError(f"Expected wPrErr (-44) on depot delete_file, got {dl.body}")

    # In Classic Mac OS File Manager, PBHOpenDF(fsRdWrPerm) downgrades to read-only access
    # on a locked volume (open_err=0) rather than failing; holding that DF FCB must refuse
    # detach with refused-busy (-47) and closing it must release cleanly.
    hf = probe.hold_fork(depot_drive, DEPOT_DATA_FILENAME, "df")
    if hf.field("open_err") != "0":
        raise AssertionError(f"Expected downgraded read open (open_err=0) on depot hold_fork, got {hf.body}")
    try:
        det_df_busy = volumes.detach(rpc_client, str(depot_path))
        if det_df_busy.ok or det_df_busy.outcome != volumes.OUTCOME_BUSY or det_df_busy.os_err != volumes.FBSY_ERR:
            raise AssertionError(
                f"Expected refused-busy (-47) while DF held open on depot, got {det_df_busy.describe()}"
            )
    finally:
        rel = probe.release_fork("df")
        if rel.field("close_err") != "0":
            raise AssertionError(f"Expected close_err=0 releasing depot DF hold, got {rel.body}")

    actual_sha = _sha256_file(depot_path)
    if actual_sha != expected_sha256:
        raise AssertionError(
            f"Depot image SHA-256 mutated after write refusal: {actual_sha} != {expected_sha256}"
        )
    return {
        "write_file": wr.body,
        "create_file": cr.body,
        "delete_file": dl.body,
        "hold_fork_df_downgraded_ro": hf.body,
        "df_busy_detach_refusal": det_df_busy.describe(),
        "release_fork_df": rel.body,
        "host_sha256_unchanged": True,
    }


def _create_work_disk(path: Path, name: str = "WorkDisk", size_bytes: int = 32 * 1024 * 1024) -> None:
    subprocess.run(
        [sys.executable, str(NATIVE_HFSPLUS), "create", "--image", str(path), "--size", str(size_bytes), "--name", name],
        check=True,
    )
    subprocess.run([sys.executable, str(NATIVE_HFSPLUS), "verify", "--image", str(path)], check=True)


def _restart_from_finder(guest: session.GuestSession, console: Any) -> Any:
    snap = waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder before Restart",
        timeout=60.0,
        snapshot_timeout=15.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    hilite.finder_shutdown_select(
        console,
        item_y=hilite.special_item_y(snap, ("Restart",)),
        confirm=lambda: session._has_reset_ack(guest.current_log_slice()),
        timeout=45.0,
    )
    guest.await_same_pid_restart(ready_timeout=240.0)
    return guest.reconnect_console(timeout=20.0)


def _shutdown_from_finder(guest: session.GuestSession, console: Any) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder before Shut Down",
        timeout=60.0,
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
        policy=shutdown_wait.WaitPolicy.for_base(90.0),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"Guest Shut Down exited {exit_code}")
    final_log = runner.read_scored_boot_log()
    return final_log, {
        "exit_code": exit_code,
        "wait": progress.to_dict(),
        "slot_outcome": runner.slot_outcome(),
        "powerdown": POWERDOWN in final_log,
    }


def _run_screen_verdict(manifest_path: Path, boot_log_path: Path) -> dict[str, Any]:
    sv = subprocess.run(
        [
            sys.executable,
            str(TOOLS / "core" / "ss-screen-verdict.py"),
            str(manifest_path),
            "--log",
            str(boot_log_path),
            "--profile",
            PROFILE,
            "--expect",
            "FINDER",
            "--json",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    ok = (
        sv.returncode == 0
        and "SCREEN-VERDICT: FINDER" in sv.stdout
        and "SCREEN-VERDICT: UNMEASURED" not in sv.stdout
        and "SCREEN-VERDICT-DSERR: status=clean" in sv.stderr
    )
    return {
        "ok": ok,
        "rc": sv.returncode,
        "stdout": sv.stdout.strip(),
        "stderr": sv.stderr.strip(),
    }


def _exercise_depot_cycle(
    *,
    tag: str,
    guest: session.GuestSession,
    console: Any,
    rpc_client: rpc.RpcClient,
    probe: disk_probe.GuestProbe,
    depot_path: Path,
    depot_info: dict[str, Any],
    work_path: Path,
    work_drive: int,
    expect_extfs: bool,
    extfs_shared: Path | None,
    artifacts: Path,
    already_attached: bool = False,
    test_suspend_refusal: bool = False,
    test_busy_detach: bool = True,
    detach_at_end: bool = True,
    frames: list[dict[str, str]],
) -> dict[str, Any]:
    """Attach (or verify attached) depot, read forks, refuse writes, refuse busy/suspend, detach."""
    driver = UiDriver(
        session=guest,
        console=console,
        artifacts_dir=artifacts,
        clock=time.monotonic,
        sleep=time.sleep,
    )
    app_name = depot_info["app_name"]
    out: dict[str, Any] = {"tag": tag, "already_attached": already_attached}

    if not already_attached:
        att = volumes.attach(rpc_client, str(depot_path), read_only=True)
        if not att.ok or att.outcome != volumes.OUTCOME_OK:
            raise AssertionError(f"[{tag}] depot attach failed: {att.describe()}")
        out["attach"] = att.describe()
        att_dup = volumes.attach(rpc_client, str(depot_path), read_only=True)
        if att_dup.outcome != volumes.OUTCOME_ALREADY:
            raise AssertionError(f"[{tag}] expected duplicate attach 'already', got {att_dup.describe()}")
        out["duplicate_attach"] = att_dup.describe()

    depot_entry = _wait_for_mount(rpc_client, str(depot_path), timeout_s=45.0)
    if not depot_entry.read_only:
        raise AssertionError(f"[{tag}] depot mounted writable instead of read_only=True: {depot_entry}")
    depot_drive = depot_entry.drive
    out["depot_entry"] = asdict(depot_entry)

    dqes, vcbs = _dump_queues(probe, guest, f"{tag}-with-depot")
    coexist = verify_coexistence_queues(
        vcbs,
        dqes,
        work_drive=work_drive,
        work_name="WorkDisk",
        depot_drive=depot_drive,
        expect_extfs=expect_extfs,
    )
    out["coexistence"] = coexist

    # Fork metadata & listing checks via File Manager probe.
    lst = probe.list_volume(depot_drive)
    names = lst.names()
    for required in (DEPOT_DATA_FILENAME, DEPOT_FORK_FILENAME, app_name):
        if required not in names:
            raise AssertionError(f"[{tag}] {required!r} missing from depot listing: {names}")
    st_data = probe.stat(depot_drive, DEPOT_DATA_FILENAME)
    st_twofork = probe.stat(depot_drive, DEPOT_FORK_FILENAME)
    st_app = probe.stat(depot_drive, app_name)
    if st_data.field("err") != "0" or int(st_data.field("lglen") or -1) != depot_info["data_file_len"]:
        raise AssertionError(f"[{tag}] data file stat mismatch: {st_data.body}")
    if st_twofork.field("err") != "0" or int(st_twofork.field("lglen") or -1) != depot_info["twofork_data_len"]:
        raise AssertionError(f"[{tag}] twofork data len mismatch: {st_twofork.body}")
    if st_app.field("err") != "0" or int(st_app.field("lglen") or -1) != depot_info["app_data_len"]:
        raise AssertionError(f"[{tag}] app PEF data len mismatch: {st_app.body}")
    out["guest_stat"] = {
        "names": list(names),
        "data_file": st_data.body,
        "twofork": st_twofork.body,
        "app_pef": st_app.body,
    }

    # Verify sibling volumes stay R/W and readable while depot is mounted.
    out["work_rw_with_depot"] = _assert_guest_rw(probe, work_drive, f"{tag}-wrk.txt", b"work-coexist")
    cd_drive = coexist["atapi_slave"]["drive"]
    cd_list = probe.list_volume(cd_drive)
    if not cd_list.names():
        raise AssertionError(f"[{tag}] ATAPI CD listing empty on drive {cd_drive}")
    out["atapi_cd_sample"] = list(cd_list.names())[:8]
    if expect_extfs and extfs_shared is not None:
        ext_payload = f"{tag}-extfs".encode("ascii")
        out["extfs_rw_with_depot"] = _assert_guest_rw(
            probe, 1, f"{tag}-ext.txt", ext_payload, check_listing=False
        )
        if (extfs_shared / f"{tag}-ext.txt").read_bytes() != ext_payload:
            raise AssertionError(f"[{tag}] ExtFS host bytes mismatch while depot attached")

    # Write refusals + host SHA-256 invariance.
    out["write_refusals"] = _assert_depot_write_refusals(
        probe, rpc_client, depot_drive, depot_path, depot_info["sha256"]
    )

    # Snapshot suspend refusal while depot is attached.
    if test_suspend_refusal:
        refused_snap = artifacts / f"{tag}-refused-snap"
        snap_reply = rpc_save_snapshot(rpc_client, refused_snap)
        if snap_reply.get("ok"):
            raise AssertionError(f"[{tag}] snapshot suspend unexpectedly succeeded while depot attached: {snap_reply}")
        if refused_snap.exists() and (refused_snap / "manifest.json").exists():
            raise AssertionError(f"[{tag}] refused snapshot left manifest behind at {refused_snap}")
        out["snapshot_suspend_refusal"] = snap_reply

    # Launch MacBinary 2-fork app directly from read-only Depot (reads PEF data fork + resource fork)
    # and verify busy-detach refusal while its resource fork FCB is open.
    if test_busy_detach:
        finder_ui.close_to_desktop(
            driver,
            timeout=20.0,
            focus_desktop=True,
        )
        snap_app = finder_ui.open_app(
            driver,
            app_name,
            folder_path=(DEPOT_VOLUME_NAME,),
            title_contains=app_name,
            timeout=60.0,
        )
        app_png = artifacts / f"{tag}_app_from_depot.png"
        console.capture(app_png)
        frames.append({"file": app_png.name, "sha256": _sha256_file(app_png)})
        time.sleep(1.0)

        det_busy = volumes.detach(rpc_client, str(depot_path))
        if det_busy.ok or det_busy.outcome != volumes.OUTCOME_BUSY or det_busy.os_err != volumes.FBSY_ERR:
            raise AssertionError(
                f"[{tag}] expected refused-busy (-47) while {app_name} open from depot, got {det_busy.describe()}"
            )
        still_present = volumes.volume_list(rpc_client).by_path(str(depot_path))
        if still_present is None or still_present.mount_state != "mounted":
            raise AssertionError(f"[{tag}] depot disappeared after busy-detach refusal: {still_present}")
        out["busy_detach_refusal"] = det_busy.describe()
        out["app_window_title"] = snap_app.front_window().title if snap_app.front_window() else ""

        finder_ui.quit_to_finder(driver, app_name=app_name, timeout=45.0, qualified=True)
        finder_png = artifacts / f"{tag}_finder_after_quit.png"
        console.capture(finder_png)
        frames.append({"file": finder_png.name, "sha256": _sha256_file(finder_png)})

    if detach_at_end:
        # Retry detach briefly only if Finder is finishing closing windows; never ignore non-busy errors.
        det_deadline = time.monotonic() + 10.0
        while True:
            det_ok = volumes.detach(rpc_client, str(depot_path))
            if det_ok.ok and det_ok.outcome == volumes.OUTCOME_OK:
                break
            if det_ok.busy and time.monotonic() < det_deadline:
                time.sleep(0.4)
                continue
            raise AssertionError(f"[{tag}] depot detach failed after idle: {det_ok.describe()}")
        if volumes.volume_list(rpc_client).by_path(str(depot_path)) is not None:
            raise AssertionError(f"[{tag}] depot still in volume_list after detach")
        dqes_after, vcbs_after = _dump_queues(probe, guest, f"{tag}-after-detach")
        verify_coexistence_queues(
            vcbs_after,
            dqes_after,
            work_drive=work_drive,
            work_name="WorkDisk",
            depot_drive=None,
            expect_extfs=expect_extfs,
        )
        out["detach_ok"] = det_ok.describe()
        if _sha256_file(depot_path) != depot_info["sha256"]:
            raise AssertionError(f"[{tag}] depot SHA-256 mutated after detach")

    return out


def run_coexistence_arm(
    *,
    arm_name: str,
    expect_extfs: bool,
    system_src: Path,
    iso_path: Path,
    depot_path: Path,
    depot_info: dict[str, Any],
    artifacts_root: Path,
) -> dict[str, Any]:
    arm_dir = artifacts_root / arm_name
    if arm_dir.exists():
        shutil.rmtree(arm_dir)
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f"g93-5-{arm_name}-", dir="/tmp")).resolve()
    probe_dir = work / "probe"
    probe_dir.mkdir()
    shared_dir = work / "extfs-shared"
    if expect_extfs:
        shared_dir.mkdir()
        (shared_dir / "host-seed.txt").write_bytes(b"g93-5-extfs-seed\n")

    sys_clone = work / "system.dsk"
    session.clone_disk(system_src, sys_clone)
    gsu.apply_off(sys_clone, source=system_src)
    sys_clone.chmod(0o600)

    work_disk = work / "work.dsk"
    _create_work_disk(work_disk, "WorkDisk")

    summary: dict[str, Any] = {
        "arm": arm_name,
        "expect_extfs": expect_extfs,
        "verdict": "UNMEASURED",
        "artifacts": str(arm_dir),
    }
    frames: list[dict[str, str]] = []

    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-5-{arm_name}-{secrets.token_hex(4)}"
                return runner

            emu_args: tuple[str, ...] = ("--fastappletalk", "false", "--noclipboard", "true")
            if expect_extfs:
                emu_args = (*emu_args, "--extfs", str(shared_dir))

            guest = session.GuestSession(
                sys_clone,
                work / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_M18_ATAPI_DEVICE": "1",
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_DELAY": "5",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(work_disk),
                    "NS_M18_DISK_VOLUME_PROBE_DIR": str(probe_dir),
                    "NS_UI_AUTH": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_SHEEPSSL": "0",
                    **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY,
                },
                emulator_args=emu_args,
                foreground_qualified=True,
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=480,
                console_transport="rpc",
            )
            def _save_log_on_exit() -> None:
                try:
                    if guest._runner is not None and guest._runner.boot_log.is_file():
                        shutil.copy2(guest._runner.boot_log, arm_dir / "boot.log")
                except Exception:
                    pass

            stack.callback(guest.close)
            stack.callback(_save_log_on_exit)
            guest.start()
            summary["lease"] = guest.lease_identity.to_dict()

            gen1_log = _wait_for_log_slice_marker(guest, "[READY] desktop settled", timeout_s=240.0)
            _wait_for_log_slice_marker(guest, "[DISK-CLASSIC] MOUNTED", timeout_s=90.0)
            if expect_extfs:
                _wait_for_log_slice_marker(guest, "[EXTFS-NEWWORLD] install mounted", timeout_s=60.0)

            rpc_bound = guest.attach_rpc(timeout=20.0)
            rpc_client = rpc_bound.client
            console = guest.attach_console(timeout=20.0)
            probe = disk_probe.GuestProbe(probe_dir)
            probe.ping(timeout=60.0)

            if expect_extfs:
                seed_stat = probe.stat(1, "host-seed.txt")
                if seed_stat.field("err") != "0":
                    raise AssertionError(f"ExtFS seed stat failed: {seed_stat.body}")
            else:
                if "[EXTFS] mounted" in gen1_log:
                    raise AssertionError("ExtFS unexpectedly mounted in extfs-off arm")

            work_entry = _wait_for_mount(rpc_client, str(work_disk), timeout_s=45.0)
            work_drive = work_entry.drive
            _dump_queues(probe, guest, "gen1-before-optical")

            opt_ins = volumes.optical_insert(rpc_client, str(iso_path))
            if not opt_ins.get("ok") or not opt_ins.get("present"):
                raise AssertionError(f"optical_insert failed: {opt_ins}")

            # Wait briefly for ATAPI CD VCB to mount.
            cd_deadline = time.monotonic() + 45.0
            while time.monotonic() < cd_deadline:
                _, vcbs0 = _dump_queues(probe, guest, "gen1-wait-cd")
                if any(v.name.startswith("Mac OS 9.2.2") for v in vcbs0):
                    break
                time.sleep(0.5)
            else:
                raise TimeoutError("ATAPI iso-922 did not mount in Gen-1")

            # Gen-1: Full depot attach -> fork read -> write refusal -> busy/suspend refusal -> detach.
            summary["gen1"] = _exercise_depot_cycle(
                tag="gen1",
                guest=guest,
                console=console,
                rpc_client=rpc_client,
                probe=probe,
                depot_path=depot_path,
                depot_info=depot_info,
                work_path=work_disk,
                work_drive=work_drive,
                expect_extfs=expect_extfs,
                extfs_shared=shared_dir if expect_extfs else None,
                artifacts=arm_dir,
                already_attached=False,
                test_suspend_refusal=True,
                test_busy_detach=True,
                detach_at_end=True,
                frames=frames,
            )

            # In extfs-on arm, capture a Work-only snapshot after depot detach (and verify it succeeds!)
            # Note: eject optical first via Finder Special->Eject + optical_eject so GuestSession can
            # restore it standalone in the `restore` arm, then reinsert optical before Restart.
            if expect_extfs:
                driver_g1 = UiDriver(session=guest, console=console, artifacts_dir=arm_dir)
                finder_ui.close_to_desktop(driver_g1, timeout=20.0, focus_desktop=True)
                snap_desk = waits.wait_for_snapshot(
                    guest.snapshot,
                    hilite.finder_authenticated,
                    step="desktop before optical eject for Work-only snapshot",
                    timeout=30.0,
                    lease=guest.runner,
                    alive=guest.runner.is_running,
                )
                console.key("esc")
                time.sleep(0.1)
                console.type_text("Mac OS 9.2.2", delay=0.05)
                time.sleep(uidump.FINDER_SELECT_SETTLE)
                cd_snap = waits.wait_for_snapshot(
                    guest.snapshot,
                    hilite.finder_authenticated,
                    step="selected optical before Special->Eject",
                    timeout=20.0,
                    lease=guest.runner,
                    alive=guest.runner.is_running,
                )
                ej_item = uidump.find_menu_item(cd_snap, "Eject", menu="Special")
                if ej_item is None or not ej_item.enabled:
                    raise AssertionError(f"Expected Special->Eject enabled on CD, got {ej_item}")
                console.key("super-e")
                _wait_for_log_slice_marker(guest, "[ATAPI-MEDIA] guest-ejected", timeout_s=20.0)
                opt_ej = volumes.optical_eject(rpc_client)
                if not opt_ej.get("ok"):
                    raise AssertionError(f"optical_eject failed: {opt_ej}")

                work_only_snap = arm_dir / "work-only-snapshot"
                snap_ok = rpc_save_snapshot(rpc_client, work_only_snap)
                if not snap_ok.get("ok"):
                    raise AssertionError(
                        f"Work-only snapshot save failed AFTER depot detach: {snap_ok}"
                    )
                summary["work_only_snapshot_save"] = {
                    "ok": True,
                    "path": str(work_only_snap),
                    "reply": snap_ok,
                }

                # Re-insert optical so Restart Gen-2 also has ATA master + ATAPI slave + Work + ExtFS.
                opt_re = volumes.optical_insert(rpc_client, str(iso_path))
                if not opt_re.get("ok") or not opt_re.get("present"):
                    raise AssertionError(f"optical re-insert failed: {opt_re}")
                cd_deadline2 = time.monotonic() + 45.0
                while time.monotonic() < cd_deadline2:
                    _, vcbs_cd2 = _dump_queues(probe, guest, "gen1-wait-cd-re")
                    if any(v.name.startswith("Mac OS 9.2.2") for v in vcbs_cd2):
                        break
                    time.sleep(0.5)

            # Restart 1 (clean Restart after depot was detached): confirm no stale depot mount/leak,
            # then re-attach depot cleanly in Gen-2 and verify full lifecycle again.
            console = _restart_from_finder(guest, console)
            _wait_for_log_slice_marker(guest, "[DISK-CLASSIC] MOUNTED", timeout_s=90.0)
            if expect_extfs:
                _wait_for_log_slice_marker(guest, "[EXTFS-NEWWORLD] install mounted", timeout_s=60.0)
            probe.ping(timeout=60.0)

            if volumes.volume_list(rpc_client).by_path(str(depot_path)) is not None:
                raise AssertionError("Stale depot entry persisted across clean Restart!")
            work_entry2 = _wait_for_mount(rpc_client, str(work_disk), timeout_s=45.0)
            dqes_g2_pre, vcbs_g2_pre = _dump_queues(probe, guest, "gen2-post-restart-clean")
            verify_coexistence_queues(
                vcbs_g2_pre,
                dqes_g2_pre,
                work_drive=work_entry2.drive,
                work_name="WorkDisk",
                depot_drive=None,
                expect_extfs=expect_extfs,
            )

            summary["gen2_clean_restart"] = _exercise_depot_cycle(
                tag="gen2",
                guest=guest,
                console=console,
                rpc_client=rpc_client,
                probe=probe,
                depot_path=depot_path,
                depot_info=depot_info,
                work_path=work_disk,
                work_drive=work_entry2.drive,
                expect_extfs=expect_extfs,
                extfs_shared=shared_dir if expect_extfs else None,
                artifacts=arm_dir,
                already_attached=False,
                test_suspend_refusal=True,
                test_busy_detach=True,
                detach_at_end=True,
                frames=frames,
            )

            # Restart 2 (unexpected Restart WHILE depot IS attached): verify whether read-only state,
            # write refusal, and clean detach hold in Gen-3 without corrupting Work/ATA/ExtFS.
            att_pre_r2 = volumes.attach(rpc_client, str(depot_path), read_only=True)
            if not att_pre_r2.ok:
                raise AssertionError(f"Pre-unexpected-restart depot attach failed: {att_pre_r2.describe()}")
            _wait_for_mount(rpc_client, str(depot_path), timeout_s=45.0)
            console = _restart_from_finder(guest, console)
            _wait_for_log_slice_marker(guest, "[DISK-CLASSIC] MOUNTED", timeout_s=90.0)
            if expect_extfs:
                _wait_for_log_slice_marker(guest, "[EXTFS-NEWWORLD] install mounted", timeout_s=60.0)
            probe.ping(timeout=60.0)

            work_entry3 = _wait_for_mount(rpc_client, str(work_disk), timeout_s=45.0)
            summary["gen3_unexpected_restart_with_depot"] = _exercise_depot_cycle(
                tag="gen3",
                guest=guest,
                console=console,
                rpc_client=rpc_client,
                probe=probe,
                depot_path=depot_path,
                depot_info=depot_info,
                work_path=work_disk,
                work_drive=work_entry3.drive,
                expect_extfs=expect_extfs,
                extfs_shared=shared_dir if expect_extfs else None,
                artifacts=arm_dir,
                already_attached=True,
                test_suspend_refusal=True,
                test_busy_detach=False,
                detach_at_end=True,
                frames=frames,
            )

            # Capture final Finder frame & perform authentic Shut Down.
            final_png = arm_dir / f"{arm_name}_finder_final.png"
            console.capture(final_png)
            frames.append({"file": final_png.name, "sha256": _sha256_file(final_png)})

            manifest_path = arm_dir / "screen_manifest.json"
            manifest_path.write_text(json.dumps({"frames": frames}, indent=2) + "\n", encoding="utf-8")

            final_log, shutdown_info = _shutdown_from_finder(guest, console)
            guest.runner.copy_artifacts(arm_dir)

            dserr_v = failure_bundle.analyze_dserr(final_log)
            vm_ev = vm_policy.read(final_log)
            vm_fails = vm_policy.policy_failures(final_log, expect="guest-controlled", disk_asks_for_vm=True)
            fp = fast_path.receipts(final_log, runner=f"g93-5-{arm_name}", best_effort_warning=True)
            sv = _run_screen_verdict(manifest_path, arm_dir / "boot.log")

            subprocess.run([sys.executable, str(NATIVE_HFSPLUS), "verify", "--image", str(work_disk)], check=True)
            depot_sha_after = _sha256_file(depot_path)
            if depot_sha_after != depot_info["sha256"]:
                raise AssertionError("Depot SHA-256 changed by end of run")

            summary["dserr"] = asdict(dserr_v)
            summary["vm"] = vm_ev.to_dict()
            summary["vm_failures"] = vm_fails
            summary["fastPath"] = fp
            summary["screen_verdict"] = sv
            summary["shutdown"] = shutdown_info
            summary["work_disk_verified"] = True
            summary["depot_sha256_after"] = depot_sha_after
            summary["verdict"] = (
                "PASS"
                if (
                    dserr_v.status == "clean"
                    and not vm_fails
                    and shutdown_info["powerdown"]
                    and shutdown_info["exit_code"] == 0
                    and sv["ok"]
                )
                else "FAIL"
            )
    except Exception as exc:
        summary["verdict"] = "FAIL"
        summary["error"] = str(exc)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    (arm_dir / "arm_result.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def run_work_only_restore_arm(
    *,
    snapshot_dir: Path,
    artifacts_root: Path,
) -> dict[str, Any]:
    """Verify Work-only snapshot captured after Depot detach restores cleanly."""
    arm_dir = artifacts_root / "work-only-restore"
    if arm_dir.exists():
        shutil.rmtree(arm_dir)
    arm_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="g93-5-restore-", dir="/tmp")).resolve()
    probe_dir = work / "probe"
    probe_dir.mkdir()
    shared_dir = work / "extfs-shared"
    shared_dir.mkdir()

    manifest = json.loads((snapshot_dir / "manifest.json").read_text(encoding="utf-8"))
    hle_entries = [d for d in manifest["disks"] if d["role"].startswith("hle_disk_")]
    if [d["role"] for d in hle_entries] != ["hle_disk_0"]:
        raise AssertionError(f"Expected only hle_disk_0 in Work-only snapshot, got {hle_entries}")

    sys_clone = work / "ata0.dsk"
    session.clone_disk(snapshot_dir / "disks" / "ata0.img", sys_clone)
    sys_clone.chmod(0o600)

    work_clone = work / "work-restore.dsk"
    session.clone_disk(snapshot_dir / hle_entries[0]["path"], work_clone)

    summary: dict[str, Any] = {
        "arm": "work-only-restore",
        "snapshot_dir": str(snapshot_dir),
        "snapshot_disks": [d["role"] for d in manifest["disks"]],
        "verdict": "UNMEASURED",
    }
    try:
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-5-restore-{secrets.token_hex(4)}"
                return runner

            guest = session.GuestSession(
                sys_clone,
                work / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_M18_ATAPI_DEVICE": "1",
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(work_clone),
                    "NS_M18_DISK_VOLUME_PROBE_DIR": str(probe_dir),
                    "NS_RESTORE_SNAPSHOT": str(snapshot_dir),
                    "NS_SNAPSHOT_RAM_MMAP": "1",
                    "NS_UI_AUTH": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY,
                },
                emulator_args=("--extfs", str(shared_dir)),
                foreground_qualified=True,
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=300,
                console_transport="rpc",
            )
            def _save_log_on_exit() -> None:
                try:
                    if guest._runner is not None and guest._runner.boot_log.is_file():
                        shutil.copy2(guest._runner.boot_log, arm_dir / "boot.log")
                except Exception:
                    pass

            stack.callback(guest.close)
            stack.callback(_save_log_on_exit)
            guest.start()
            summary["lease"] = guest.lease_identity.to_dict()

            _wait_for_log_slice_marker(guest, "[SNAPSHOT-RESTORE] status=ok", timeout_s=120.0)
            rpc_bound = guest.attach_rpc(timeout=20.0)
            rpc_client = rpc_bound.client
            console = guest.attach_console(timeout=20.0)
            deadline = time.monotonic() + 30.0
            while not rpc_client.get_snapshot_status().get("restore_completed"):
                if time.monotonic() >= deadline:
                    raise TimeoutError("Snapshot restore_completed stayed false")
                time.sleep(0.3)

            work_entry = _wait_for_mount(rpc_client, str(work_clone), timeout_s=45.0)
            probe = disk_probe.GuestProbe(probe_dir)
            probe.ping(timeout=60.0)
            # Confirm earlier Work Disk write survived detach + save + restore, and new write works.
            prior_st = probe.stat(work_entry.drive, "gen1-wrk.txt")
            if prior_st.field("err") != "0":
                raise AssertionError(f"Restored WorkDisk missing gen1-wrk.txt: {prior_st.body}")
            summary["post_restore_work_rw"] = _assert_guest_rw(
                probe, work_entry.drive, "post-restore.txt", b"restored-ok"
            )
            summary["prior_work_stat"] = prior_st.body

            frames = []
            for idx in range(3):
                png = arm_dir / f"restore_finder_{idx}.png"
                console.capture(png)
                frames.append({"file": png.name, "sha256": _sha256_file(png)})
                if idx < 2:
                    time.sleep(0.5)
            manifest_path = arm_dir / "screen_manifest.json"
            manifest_path.write_text(
                json.dumps({"frames": frames}, indent=2) + "\n",
                encoding="utf-8",
            )

            final_log, shutdown_info = _shutdown_from_finder(guest, console)
            guest.runner.copy_artifacts(arm_dir)

            dserr_v = failure_bundle.analyze_dserr(final_log)
            vm_ev = vm_policy.read(final_log)
            fp = fast_path.receipts(final_log, runner="g93-5-work-only-restore", best_effort_warning=True)
            restore_marker_ok = "[SNAPSHOT-RESTORE] status=ok" in final_log
            vm_policy_ok = vm_ev.policy == "guest-controlled"
            fastpath_ok = fp.get("jitFastPathState") == "LIVE" and not fp.get("jitFastPathHeld")
            subprocess.run([sys.executable, str(NATIVE_HFSPLUS), "verify", "--image", str(work_clone)], check=True)

            summary["dserr"] = asdict(dserr_v)
            summary["vm"] = vm_ev.to_dict()
            summary["fastPath"] = fp
            summary["restore_marker_ok"] = restore_marker_ok
            summary["vm_policy_ok"] = vm_policy_ok
            summary["fastpath_ok"] = fastpath_ok
            summary["work_disk_verified"] = True
            summary["shutdown"] = shutdown_info
            summary["verdict"] = (
                "PASS"
                if (
                    restore_marker_ok
                    and vm_policy_ok
                    and fastpath_ok
                    and dserr_v.status == "clean"
                    and shutdown_info["powerdown"]
                    and shutdown_info["exit_code"] == 0
                )
                else "FAIL"
            )
    except Exception as exc:
        summary["verdict"] = "FAIL"
        summary["error"] = str(exc)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    (arm_dir / "arm_result.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--system", type=Path, default=None)
    ap.add_argument("--optical", type=Path, default=None)
    ap.add_argument("--app-bin", type=Path, default=None)
    ap.add_argument(
        "--artifacts",
        type=Path,
        default=None,
    )
    ap.add_argument("--arm", choices=("all", "extfs-on", "extfs-off", "restore"), default="all")
    args = ap.parse_args(argv)

    artifacts = (
        args.artifacts
        if args.artifacts is not None
        else sheeplib_dumps.dumps_root() / "os93-beta1-20261230" / "spike-3-depot"
    ).resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    system_src = _resolve_asset("disk-bench-clean", args.system)
    iso_path = _resolve_optical(args.optical)
    app_bin = _discover_app_bin(args.app_bin)

    depot_dir = artifacts / "depot-fixture"
    depot_info = build_depot_image(depot_dir, app_bin)
    depot_path = Path(depot_info["path"])

    binary = (SHEEPSHAVER / "src" / "Unix" / "SheepShaver").resolve(strict=True)
    build_id_proc = subprocess.run(
        [str(TOOLS / "core" / "build-identity"), "--json", str(binary)],
        capture_output=True,
        text=True,
        check=True,
    )

    results: dict[str, Any] = {
        "spike": "G93-5 (#366)",
        "profile": PROFILE,
        "system_source": str(system_src),
        "optical_iso": str(iso_path),
        "binary_path": str(binary),
        "binary_sha256": _sha256_file(binary),
        "build_identity": json.loads(build_id_proc.stdout),
        "depot_fixture": depot_info,
        "arms": {},
    }

    if args.arm in ("all", "extfs-on"):
        results["arms"]["extfs-on"] = run_coexistence_arm(
            arm_name="extfs-on",
            expect_extfs=True,
            system_src=system_src,
            iso_path=iso_path,
            depot_path=depot_path,
            depot_info=depot_info,
            artifacts_root=artifacts,
        )
    if args.arm in ("all", "extfs-off"):
        results["arms"]["extfs-off"] = run_coexistence_arm(
            arm_name="extfs-off",
            expect_extfs=False,
            system_src=system_src,
            iso_path=iso_path,
            depot_path=depot_path,
            depot_info=depot_info,
            artifacts_root=artifacts,
        )
    if args.arm in ("all", "restore"):
        snap_dir = artifacts / "extfs-on" / "work-only-snapshot"
        if snap_dir.is_dir():
            results["arms"]["work-only-restore"] = run_work_only_restore_arm(
                snapshot_dir=snap_dir,
                artifacts_root=artifacts,
            )
        else:
            results["arms"]["work-only-restore"] = {
                "arm": "work-only-restore",
                "verdict": "UNMEASURED",
                "error": f"missing Work-only snapshot at {snap_dir}",
            }

    arm_verdicts = [a.get("verdict") for a in results["arms"].values()]
    results["verdict"] = "PASS" if arm_verdicts and all(v == "PASS" for v in arm_verdicts) else "KILL"

    (artifacts / "spike3-results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"verdict": results["verdict"], "arms": {k: v.get("verdict") for k, v in results["arms"].items()}}, indent=2))
    return 0 if results["verdict"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
