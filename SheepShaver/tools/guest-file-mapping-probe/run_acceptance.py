#!/usr/bin/env python3
"""Run the #1151 File Mapping acceptance journey through an isolated slot boot.

The host does not inspect the exchange disk while SheepShaver owns it. Finder
launches the guest application, authentic shutdown completes, and only then does
the read-only HFS reader extract and validate the guest-written receipt.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path
from typing import NamedTuple


HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
REPO = TOOLS.parent.parent
E2E = REPO / "SheepShaver" / "e2e"
SLOT_BOOT = TOOLS / "ss-slot-boot.sh"
PREFS = HERE / "acceptance-vnc.prefs"
APP_NAME = "FileMappingProbe"
RECEIPT_NAME = "File Mapping Probe Receipt"
PARENT_NS_ENV_ALLOWLIST = frozenset()

sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(E2E))
from sheeplib import hfs as hfs_mod, media as media_mod  # noqa: E402
import apm as apm_mod  # noqa: E402
from sse2e import newworld, q1a_review_handshake, qemu_ui, uidump  # noqa: E402
from sse2e.vnc import Vnc  # noqa: E402
import run_newworld  # noqa: E402
import run_newworld_virtual_memory as vm_gate  # noqa: E402
import run_siliconsheep_shared_folder as shared_gate  # noqa: E402
import ns_hfs_vm_off_delta as hfs_delta  # noqa: E402

_spec = importlib.util.spec_from_file_location("fmap_receipt", HERE / "receipt.py")
if _spec is None or _spec.loader is None:
    raise RuntimeError("could not load File Mapping receipt parser")
_receipt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_receipt)


class AcceptanceError(RuntimeError):
    pass


class VmSelectionUnavailable(AcceptanceError):
    """The live popup is known, but its menu cannot be semantically selected."""


class ReviewLeaseChanged(AcceptanceError):
    """The reviewed frame no longer belongs to the active slot lease."""


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def private_clone(source: Path, destination: Path) -> str:
    """Make an APFS copy-on-write clone; never fall back to a full or shared copy."""
    if destination.exists():
        raise AcceptanceError(f"private clone destination already exists: {destination}")
    completed = subprocess.run(
        ["cp", "-c", "-n", str(source), str(destination)],
        text=True, capture_output=True,
    )
    if completed.returncode != 0 or not destination.is_file():
        detail = (completed.stderr or completed.stdout).strip()
        raise AcceptanceError(f"copy-on-write clone failed for {source}: {detail}")
    destination.chmod(0o644)
    return "cp-c"


def build_command(system: Path, exchange: Path, ui_dir: Path, nvram_home: Path,
                  timeout: int) -> list[str]:
    return [
        str(SLOT_BOOT), "--profile", "heavy-finder", "--prefs", str(PREFS),
        "--timeout", str(timeout),
        "--setenv", f"NS_M18_ATA_IMAGE={system}",
        "--setenv", f"NS_M18_ATA_SLAVE_IMAGE={exchange}",
        "--setenv", "NS_M18_ATA_SLAVE_REMOVABLE=1",
        "--setenv", f"NS_UI_DUMP_DIR={ui_dir}",
        "--setenv", f"HOME={nvram_home}",
        "--setenv", "NS_FILE_MAPPING_GESTALT_OBSERVER=1",
    ]


def acceptance_subprocess_env(parent: dict[str, str] | None = None) -> dict[str, str]:
    """Keep host necessities while denying undeclared NewSheep experiment state."""
    inherited = os.environ if parent is None else parent
    return {key: value for key, value in inherited.items()
            if not key.startswith("NS_") or key in PARENT_NS_ENV_ALLOWLIST}


class HfsPartition(NamedTuple):
    ordinal: int
    apm_index: int
    start_block: int
    block_count: int
    volume: str


def hfs_partitions(exchange: Path) -> list[HfsPartition]:
    """Return bounded APM/HFS identities using the same reader as extraction."""
    media_bytes = exchange.stat().st_size
    if media_bytes % apm_mod.BS:
        raise AcceptanceError("exchange byte length is not a whole APM block")
    media_blocks = media_bytes // apm_mod.BS
    with exchange.open("rb") as stream:
        header = stream.read(2 * apm_mod.BS)
        if (len(header) < 2 * apm_mod.BS or header[:2] != b"ER"
                or int.from_bytes(header[2:4], "big") != apm_mod.BS
                or header[512:514] != b"PM"):
            raise AcceptanceError("exchange is not an APM disk")
        map_count = int.from_bytes(header[516:520], "big")
        if map_count < 1 or map_count > 4096:
            raise AcceptanceError(f"exchange has invalid APM map count {map_count}")
        stream.seek(apm_mod.BS)
        table = stream.read(map_count * apm_mod.BS)
        if len(table) != map_count * apm_mod.BS:
            raise AcceptanceError("exchange has a truncated APM table")
        names: list[HfsPartition] = []
        for map_index in range(1, map_count + 1):
            entry = table[(map_index - 1) * apm_mod.BS:map_index * apm_mod.BS]
            if entry[:2] != b"PM":
                raise AcceptanceError(f"exchange has invalid APM entry {map_index}")
            if int.from_bytes(entry[0x04:0x08], "big") != map_count:
                raise AcceptanceError(f"exchange APM entry {map_index} disagrees on map count")
            ptype = entry[0x30:0x50].split(b"\0", 1)[0].decode("ascii", "replace")
            if ptype != "Apple_HFS":
                continue
            start = int.from_bytes(entry[0x08:0x0c], "big")
            count = int.from_bytes(entry[0x0c:0x10], "big")
            if not count or start >= media_blocks or count > media_blocks - start:
                raise AcceptanceError(f"HFS partition at APM entry {map_index} is out of bounds")
            try:
                hfs_volume = hfs_mod.HfsVolume(
                    stream, base=start * apm_mod.BS, size=count * apm_mod.BS)
            except hfs_mod.HfsError as exc:
                raise AcceptanceError(
                    f"HFS partition at APM entry {map_index} is unreadable: {exc}") from exc
            names.append(HfsPartition(
                ordinal=len(names) + 1, apm_index=map_index,
                start_block=start, block_count=count, volume=hfs_volume.volname))
    return names


def select_hfs_partition(partitions: list[HfsPartition], volume: str,
                         explicit: int | None) -> HfsPartition:
    matches = [part for part in partitions if part.volume == volume]
    if explicit is not None:
        actual = next((part for part in partitions if part.ordinal == explicit), None)
        if actual is None:
            raise AcceptanceError(f"HFS ordinal {explicit} does not exist")
        if actual.volume != volume:
            raise AcceptanceError(
                f"HFS ordinal {explicit} is volume {actual.volume!r}, not {volume!r}")
        return actual
    if len(matches) != 1:
        raise AcceptanceError(
            f"volume {volume!r} must identify exactly one HFS partition; "
            f"matches={[part.ordinal for part in matches]}")
    return matches[0]


def stopped_hfs_copy(exchange: Path, output: Path, *, volume: str,
                     hfs_ordinal: int | None,
                     expected: HfsPartition) -> dict[str, object]:
    """Read one exact root receipt after shutdown, without mounting or mutation."""
    info = media_mod.inspect(exchange)
    if info.kind not in {"apm-hfs-data", "apm-ata"}:
        raise AcceptanceError(
            f"exchange is no longer one writable APM/HFS data volume: {info.kind}")
    selected = select_hfs_partition(hfs_partitions(exchange), volume, hfs_ordinal)
    if selected != expected:
        raise AcceptanceError(
            "stopped exchange identity drifted from its prelaunch census: "
            f"before={expected!r} after={selected!r}")
    if output.exists():
        raise AcceptanceError(f"receipt artifact already exists: {output}")
    try:
        with exchange.open("rb") as stream:
            hfs_volume = hfs_mod.HfsVolume(
                stream, base=selected.start_block * apm_mod.BS,
                size=selected.block_count * apm_mod.BS)
            if hfs_volume.volname != selected.volume:
                raise AcceptanceError("HFS volume identity changed between census and extraction")
            files, _folders = hfs_volume.catalog_records()
            matches = [record for record in files
                       if record.name == RECEIPT_NAME
                       and record.parent == 2
                       and hfs_volume.path_of(record) == (RECEIPT_NAME,)]
            if len(matches) != 1:
                raise AcceptanceError(
                    f"expected exactly one root receipt {RECEIPT_NAME!r}; found {len(matches)}")
            record = matches[0]
            if record.dlen < 1 or record.dlen > 64 * 1024:
                raise AcceptanceError(
                    f"root receipt has unsafe data-fork size {record.dlen}")
            payload = hfs_volume.read_fork(record)
            extents = hfs_volume.fork_extents(record)
    except hfs_mod.HfsError as exc:
        raise AcceptanceError(f"stopped HFS receipt read failed: {exc}") from exc
    with output.open("xb") as artifact:
        artifact.write(payload)
    digest = hashlib.sha256(payload).hexdigest()
    return {
        "hfsOrdinal": selected.ordinal, "apmIndex": selected.apm_index,
        "startBlock": selected.start_block, "blockCount": selected.block_count,
        "volume": selected.volume, "rootPath": f":{RECEIPT_NAME}",
        "cnid": record.cnid, "parentCNID": record.parent,
        "finderTypeHex": bytes(record.ftype).hex(),
        "finderCreatorHex": bytes(record.creator).hex(),
        "bytes": len(payload), "sha256": digest, "artifact": str(output),
        "extents": [{"fileOffset": item.file_offset,
                     "imageOffset": item.image_offset, "length": item.length,
                     "allocatedLength": item.allocated_length}
                    for item in extents],
    }


def qualify_vm_terminal(text: str) -> dict[str, object]:
    """Require the observer's one stable terminal and exact organic vm=0x3f."""
    terminal = vm_gate.parse_file_mapping_terminal(text)
    fields = terminal.get("fields", {})
    exact = (terminal.get("status") == "PASS"
             and fields.get("vm_err_raw") == 0
             and fields.get("vm_attrs") == 0x3f
             and fields.get("vm_present") == 1
             and fields.get("file_mapping_on") == 1)
    return {**terminal, "exactVm3f": exact}


def exact_lease_identity(run_dir: Path) -> tuple[int, str]:
    """Read PID and start/run token from one lease snapshot."""
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
    raw = lease.get("emu_pid")
    start = lease.get("start")
    recorded_run = lease.get("rundir")
    if (not raw or not raw.isdigit() or not start or not start.isdigit()
            or recorded_run != str(run_dir)):
        raise AcceptanceError("slot lease lacks one exact PID/start/run identity")
    return int(raw), f"{start}:{run_dir.name}"


def exact_lease_pid(run_dir: Path) -> int:
    lease = newworld.key_value_file(run_dir.parents[1] / "lease")
    raw = lease.get("emu_pid")
    if not raw or not raw.isdigit():
        raise AcceptanceError("slot lease did not publish an exact emulator PID")
    return int(raw)


def exact_lease_start_token(run_dir: Path) -> str:
    """Bind operator review to this slot lease, not merely a recyclable PID."""
    return exact_lease_identity(run_dir)[1]


def reviewed_held_menu_select(
        vnc: Vnc, *, origin_bounds: tuple[int, int, int, int],
        role: str, target_label: str, semantic_nonce: str, frame_seq: int,
        epoch: int, run_dir: Path, review_dir: Path, timeout: float,
        action: dict[str, object], persist) -> dict[str, object]:
    """Select one reviewed row while preserving the original held gesture.

    The semantic caller authenticates the menu and origin rectangle. The human
    may name only the admitted target in the exact immutable frame captured
    after mouseDown; a response from any other frame, lease, origin or label is
    rejected before the pointer moves away from the origin.
    """
    if timeout <= 0:
        raise AcceptanceError("held-menu review timeout must be positive")
    if (len(origin_bounds) != 4 or any(type(value) is not int for value in origin_bounds)):
        raise AcceptanceError("held-menu origin is not four authenticated integers")
    left, top, right, bottom = origin_bounds
    if left >= right or top >= bottom:
        raise AcceptanceError("held-menu origin rectangle is empty")
    review_dir.mkdir(parents=True, exist_ok=True)
    stem = f"{role}-{semantic_nonce}"
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", stem):
        raise AcceptanceError("held-menu semantic nonce is not artifact-safe")
    frame_path = review_dir / f"{stem}.png"
    request_path = review_dir / f"{stem}.request.json"
    response_path = review_dir / f"{stem}.response.json"
    if any(path.exists() for path in (frame_path, request_path, response_path)):
        raise AcceptanceError("refusing stale or replayed held-menu review artifacts")
    # Bind the semantic origin and the gesture to one lease snapshot before any
    # input. The capture callback checks this same tuple again before it makes a
    # review request visible, then once more immediately before the drag.
    gesture_identity = exact_lease_identity(run_dir)

    action.update({
        "input": "same-held-reviewed-menu-drag",
        "originRect": list(origin_bounds),
        "targetLabel": target_label,
        "frame": str(frame_path),
        "request": str(request_path),
        "response": str(response_path),
        "inputStatus": "ABOUT_TO_HOLD",
        "confirmed": False,
    })
    persist()

    def review(captured: str):
        captured_path = Path(captured)
        # Freeze the exact bytes before publishing authority to a reviewer.
        captured_path.chmod(0o444)
        raw_digest = sha256(captured_path)
        from PIL import Image
        with Image.open(captured_path) as image:
            width, height = image.size
        normalized = qemu_ui.normalized_frame_sha256(captured_path)
        if exact_lease_identity(run_dir) != gesture_identity:
            raise ReviewLeaseChanged(
                "slot lease changed between held-menu gesture and frame publication")
        request = q1a_review_handshake.make_held_menu_request(
            nonce=semantic_nonce, pid=gesture_identity[0],
            start_token=gesture_identity[1], epoch=epoch,
            frame_seq=frame_seq, frame_file=captured_path.name,
            frame_raw_sha256=raw_digest,
            frame_normalized_sha256=normalized,
            frame_width=width, frame_height=height, role=role,
            allowed_label=target_label, origin_bounds=origin_bounds)
        q1a_review_handshake.publish_held_menu_request(request_path, request)
        action.update({
            "inputStatus": "HELD_AWAITING_REVIEW",
            "frameRawSha256": raw_digest,
            "frameNormalizedSha256": normalized,
        })
        persist()
        region = q1a_review_handshake.wait_for_held_menu_response(
            request_path, response_path, request, timeout=timeout)
        if region.label != target_label or \
                region.frame_normalized_sha256 != normalized:
            raise AcceptanceError("reviewed held-menu target lost its frame/label binding")
        action["reviewedTargetRect"] = list(region.bounds)
        action["inputStatus"] = "REVIEWED_ABOUT_TO_DRAG"
        persist()
        # The reviewed pixels cannot authorize input on a recycled VNC endpoint.
        # Make this the final operation before returning the drag target to the
        # transport layer; all evidence publication is already complete.
        if exact_lease_identity(run_dir) != gesture_identity:
            raise ReviewLeaseChanged(
                "slot lease changed after held-menu review and before drag")
        return region.bounds

    action["inputStatus"] = "HOLD_ABOUT_TO_SEND"
    persist()
    try:
        bounds = vnc.held_menu_review_select(
            (left + right) // 2, (top + bottom) // 2,
            str(frame_path), review)
    except q1a_review_handshake.ReviewHandshakeError as exc:
        action["inputStatus"] = "HELD_CANCELLED_REVIEW_REFUSED"
        persist()
        raise VmSelectionUnavailable(
            f"held-menu review refused before selection: {exc}") from exc
    except ReviewLeaseChanged as exc:
        action["inputStatus"] = "HELD_CANCELLED_IDENTITY_LOST"
        persist()
        raise VmSelectionUnavailable(
            f"held-menu review identity changed before selection: {exc}") from exc
    except Exception:
        action["inputStatus"] = "UNKNOWN_IF_SENT"
        persist()
        raise
    action["inputStatus"] = "SENT"
    persist()
    return {"targetRect": list(bounds),
            "frameNormalizedSha256": action["frameNormalizedSha256"]}


def authentic_guest_shutdown(run_dir: Path, proc: subprocess.Popen[str], reader,
                              vnc: Vnc | None,
                              boot_log: Path) -> tuple[dict[str, object], str]:
    """Request guest shutdown, finish teardown, then return its measured evidence.

    The result writer must run only after this helper returns.  If the authentic
    request times out, the exact same lease PID receives diagnostic SIGTERM and
    is awaited before an unauthenticated lifecycle record is returned.
    """
    pid = exact_lease_pid(run_dir)
    os.kill(pid, signal.SIGUSR1)
    timed_out = False
    try:
        wrapper_code = proc.wait(timeout=90.0)
    except subprocess.TimeoutExpired:
        timed_out = True
        os.kill(pid, signal.SIGTERM)
        try:
            wrapper_code = proc.wait(timeout=20.0)
        except subprocess.TimeoutExpired as exc:
            raise AcceptanceError(
                "exact lease emulator did not stop after authentic shutdown and diagnostic stop"
            ) from exc
    reader.thread.join(timeout=2.0)
    vnc_close_error = None
    try:
        if vnc is not None:
            vnc.close()
    except Exception as exc:
        # The emulator is already stopped and lifecycle authority comes from
        # its log. A stale client left by an interrupted reconnect must not
        # move evidence writing ahead of process teardown.
        vnc_close_error = repr(exc)
    final_log = boot_log.read_text(errors="replace")
    required = (
        "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.",
        "[DUMP-DONE] atexit dumps complete",
    )
    missing = [marker for marker in required if marker not in final_log]
    evidence = {
        "requested": True, "signal": "SIGUSR1", "emuPid": pid,
        "wrapperExit": wrapper_code, "requiredMarkers": list(required),
        "missingMarkers": missing, "timedOut": timed_out,
        "diagnosticFallback": "SIGTERM" if timed_out else None,
        "vncCloseError": vnc_close_error,
        "authenticated": not timed_out and wrapper_code == 0 and not missing,
    }
    return evidence, final_log


def open_exchange_volume(vnc: Vnc, ui_dir: Path, proc: subprocess.Popen[str],
                         volume: str):
    """Converge on Finder's desktop before type-to-selecting the exchange volume."""
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    return uidump.finder_open_and_wait(
        vnc, ui_dir, volume, timeout=20.0,
        alive=lambda: proc.poll() is None,
    )


def visible_front_modal(snap) -> bool:
    front = snap.front_window()
    return bool(front is not None and front.active and front.visible and front.is_dialog)


def probe_modal_owned(boot_text: str) -> bool:
    """Bind a UIDUMP modal to the probe's independently reported front process."""
    app_lines = [line for line in boot_text.splitlines() if line.startswith("[APP] ")]
    return bool(app_lines and re.search(
        rf"frontApp='{re.escape(APP_NAME)}' modal=1(?: |$)", app_lines[-1]))


def persist_snapshot(snap, work: Path, stem: str) -> dict[str, str]:
    raw = work / f"{stem}.uidump.json"
    rendered = work / f"{stem}.uidump.txt"
    raw.write_text(json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
    rendered.write_text(snap.render() + "\n")
    return {"raw": str(raw), "rendered": str(rendered)}


def dismiss_owned_probe_modal(vnc: Vnc, ui_dir: Path, proc: subprocess.Popen[str],
                              *, timeout: float = 12.0, snapshot_fn=uidump.snapshot,
                              monotonic=time.monotonic, sleep=time.sleep):
    """Acknowledge one measured probe dialog, then prove no modal remains.

    Return is ordinary guest input to the dialog's default button.  This does
    not assert or manufacture probe success; callers retain the modal as a
    failure artifact and score it independently of cleanup.
    """
    vnc.key("return")
    deadline = monotonic() + timeout
    last = None
    while monotonic() < deadline:
        if proc.poll() is not None:
            return None
        try:
            last = snapshot_fn(ui_dir, timeout=3.0)
        except (TimeoutError, OSError):
            sleep(0.3)
            continue
        if not visible_front_modal(last):
            return last
        sleep(0.3)
    detail = last.render() if last is not None else "no post-dismiss UIDUMP"
    raise AcceptanceError(f"probe modal did not dismiss safely:\n{detail}")


def validate_vm_media(system: Path, exchange: Path, *,
                      system_volume: str = "Mac OS 9.2.1",
                      writable_installed_system: bool = False) -> dict[str, object]:
    primary = media_mod.inspect(system)
    if primary.kind != "apm-ata" or not primary.has_ata_driver:
        raise AcceptanceError("VM arm requires a driver-backed ATA primary")
    if primary.volume != system_volume:
        raise AcceptanceError(
            f"VM arm primary is volume {primary.volume!r}, not {system_volume!r}")
    if primary.partition_index != 6:
        raise AcceptanceError("VM arm primary must use the reviewed ATA partition 6 shape")
    if primary.partition_locked is True and not writable_installed_system:
        primary_mode = "locked-disk-ata-921"
    elif primary.partition_locked is False and writable_installed_system:
        # The fresh-install path deliberately leaves its target writable so the
        # authentic 9.2.1 Memory CDEV can persist VM state and its paging file.
        # Require the installation journey's full-size, driver-backed product
        # shape here; accepting any unlocked boot volume would turn calibration
        # into an accidental mutation path for unrelated media.
        if system.stat().st_size < 2 * 1024 * 1024 * 1024:
            raise AcceptanceError(
                "writable VM arm primary must be a fresh target of at least 2 GiB")
        primary_mode = "writable-installed-921"
    elif primary.partition_locked is True:
        raise AcceptanceError("writable installed-system mode rejects a locked primary")
    elif primary.partition_locked is False:
        raise AcceptanceError(
            "writable primary requires explicit --writable-installed-system")
    else:
        raise AcceptanceError("VM arm primary did not publish its APM write policy")
    if exchange.stat().st_size < 384 * 1024 * 1024:
        raise AcceptanceError("VM arm requires a writable exchange of at least 384 MiB")
    secondary = media_mod.inspect(exchange)
    if secondary.kind != "apm-ata" or not secondary.has_ata_driver:
        raise AcceptanceError("VM arm requires a driver-backed ATA secondary")
    return {
        "primary": {"kind": primary.kind, "partition": primary.partition_index,
                    "locked": primary.partition_locked,
                    "driverBacked": primary.has_ata_driver,
                    "volume": primary.volume, "mode": primary_mode,
                    "bytes": system.stat().st_size},
        "secondary": {"kind": secondary.kind, "bytes": exchange.stat().st_size,
                      "driverBacked": secondary.has_ata_driver},
    }


def validate_installed_memory(system: Path) -> dict[str, object]:
    """Prove the exact installed Memory CDEV from a stopped HFS+ catalog.

    A writable volume name is navigation identity, not OS provenance.  The raw
    endpoint producer independently validates the complete catalog, Finder
    blessing, wrapper/volume-header geometry and clean-unmount state before we
    admit this one exact resource-bearing path.
    """
    endpoint = hfs_delta.produce_raw_endpoint(system)
    try:
        matches = [
            item for item in endpoint["catalogInventory"]
            if item["type"] == "file"
            and item["path"] == "/System Folder/Control Panels/Memory"
        ]
        if len(matches) != 1:
            return {
                "status": "INCONCLUSIVE",
                "reason": ("writable installed primary lacks one exact "
                           ":System Folder:Control Panels:Memory"),
                "exactPath": "/System Folder/Control Panels/Memory",
                "matches": len(matches),
                "cleanUnmounted": endpoint["cleanUnmounted"],
                "contentIdentity": endpoint["identity"],
                "volume": endpoint["volume"],
            }
        memory = matches[0]
        resource = memory["resourceFork"]
        if resource["size"] <= 0 or resource["extentCoverage"] != "full":
            return {
                "status": "INCONCLUSIVE",
                "reason": "installed Memory control panel resource fork is empty or incomplete",
                "exactPath": memory["path"],
                "resourceFork": resource,
                "cleanUnmounted": endpoint["cleanUnmounted"],
                "contentIdentity": endpoint["identity"],
                "volume": endpoint["volume"],
            }
        if endpoint["cleanUnmounted"] is not True:
            return {
                "status": "INCONCLUSIVE",
                "reason": ("writable installed primary is not authenticated as "
                           "cleanly unmounted"),
                "exactPath": memory["path"],
                "resourceFork": resource,
                "cleanUnmounted": False,
                "contentIdentity": endpoint["identity"],
                "volume": endpoint["volume"],
            }
        return {
            "status": "PASS",
            "basis": "read-only stopped raw-image APM/HFS+ catalog and Finder blessing",
            "exactPath": memory["path"],
            "cnid": memory["cnid"],
            "parentCNID": memory["parentCNID"],
            "dataFork": memory["dataFork"],
            "resourceFork": resource,
            "cleanUnmounted": True,
            "contentIdentity": endpoint["identity"],
            "volume": endpoint["volume"],
        }
    finally:
        endpoint["_reader"].close()


def memory_item_inventory(snap) -> list[dict[str, object]]:
    front = snap.front_window()
    if front is None or "Memory" not in front.title or not front.visible or front.suspect:
        raise AcceptanceError("calibration snapshot is not an authenticated Memory window")
    inventory = []
    for item in front.items:
        live_title = item.live.title if item.live is not None else None
        inventory.append({
            "index": item.index, "type": item.type, "text": item.text,
            "liveTitle": live_title, "liveState": item.live_state,
            "actionable": item.actionable, "value": item.value,
            "rect": [item.rect.left, item.rect.top, item.rect.right, item.rect.bottom],
        })
    return inventory


def calibrate_memory_921(vnc: Vnc, ui_dir: Path, proc: subprocess.Popen[str],
                         work: Path, system_volume: str) -> dict[str, object]:
    """Capture the 9.2.1 Memory UI without choosing a control or changing VM."""
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    uidump.finder_open_and_wait(
        vnc, ui_dir, system_volume, timeout=20.0,
        alive=lambda: proc.poll() is None)
    uidump.finder_open_and_wait(
        vnc, ui_dir, "System Folder", parent_title=system_volume, timeout=20.0,
        alive=lambda: proc.poll() is None)
    uidump.finder_open_and_wait(
        vnc, ui_dir, "Control Panels", parent_title="System Folder", timeout=20.0,
        alive=lambda: proc.poll() is None)
    before = uidump.snapshot(ui_dir, timeout=10.0)
    old = before.front_window()
    old_ptr = vm_gate.window_ptr(before, old) if old is not None else None
    vnc.key("esc")
    uidump.finder_open(vnc, "Memory")
    deadline = time.monotonic() + 30.0
    memory = None
    while time.monotonic() < deadline and proc.poll() is None:
        candidate = uidump.snapshot(ui_dir, timeout=5.0)
        front = candidate.front_window()
        new_ptr = vm_gate.window_ptr(candidate, front) if front is not None else None
        if (candidate.raw.get("sysVersion") == "9.2.1" and front is not None
                and "Memory" in front.title and front.visible and not front.suspect
                and old_ptr is not None and new_ptr is not None and new_ptr != old_ptr):
            memory = candidate
            break
        time.sleep(0.3)
    if memory is None:
        raise AcceptanceError("9.2.1 Memory panel did not replace Control Panels")
    paths = persist_snapshot(memory, work, "memory-921-calibration")
    screenshot = work / "memory-921-calibration.png"
    vnc.capture(str(screenshot))
    inventory = memory_item_inventory(memory)
    on = [row for row in inventory if row["text"] == "On" or row["liveTitle"] == "On"]
    off = [row for row in inventory if row["text"] == "Off" or row["liveTitle"] == "Off"]
    popup_candidates = [
        row for row in inventory
        if row["type"] == "control" and row["liveState"] == "live"
        and row["liveTitle"] not in (None, "", "On", "Off")
    ]
    record = {
        "status": "CALIBRATION_NEEDED", "sysVersion": "9.2.1",
        "artifacts": {**paths, "screenshot": str(screenshot)},
        "items": inventory, "onCandidates": on, "offCandidates": off,
        "popupCandidates": popup_candidates,
        "claimBoundary": (
            "No control was clicked. Candidate identity is frame-derived only; a later arm "
            "must prove unique live On/Off controls and the writable-volume popup/menu."
        ),
    }
    (work / "memory-921-calibration.json").write_text(
        json.dumps(record, indent=2, sort_keys=True) + "\n")
    vnc.key("super-q")
    # Close only measured Finder windows after the CDEV quits, so the later
    # Power-key request cannot confuse Memory with its shutdown dialog.
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    return record


def memory_921_controls(snap, *, system_volume: str,
                        exchange_volume: str) -> dict[str, object]:
    """Authenticate the live 9.2.1 VM radio pair and paging-volume popup.

    The installed 9.2.1 DITL is intentionally not pinned to 9.2.2 item numbers.
    Each action instead derives from one fresh, active Memory window and requires
    unique live controls.  Ambiguous titles or controls fail closed rather than
    turning a remembered coordinate into guest state.
    """
    front = snap.front_window()
    if not (
        snap.raw.get("sysVersion") == "9.2.1"
        and front is not None and "Memory" in front.title
        and front.active and front.visible and not front.suspect
        and not snap.modal_active
    ):
        raise AcceptanceError("VM action lacks one authenticated active 9.2.1 Memory window")

    def titled(title: str):
        return [item for item in front.items
                if item.type == "control" and item.live_state == "live"
                and item.live is not None and item.live.title == title]

    on_items = titled("On")
    off_items = titled("Off")
    if len(on_items) != 1 or len(off_items) != 1:
        raise AcceptanceError(
            f"VM action requires unique live On/Off controls; "
            f"found {len(on_items)}/{len(off_items)}")
    on, off = on_items[0], off_items[0]
    for name, item in (("On", on), ("Off", off)):
        if (item.actionable is not True or item.hidden is not False
                or item.live.visible is not True or item.value not in (0, 1)):
            raise AcceptanceError(f"VM {name} control is not live, visible and Boolean")
    if on.rect.center == off.rect.center or (on.value, off.value) not in ((1, 0), (0, 1)):
        raise AcceptanceError(
            f"VM On/Off controls do not form one exclusive pair: {on.value}/{off.value}")

    admitted_titles = {system_volume, exchange_volume}
    popups = [item for item in front.items
              if item.type == "control" and item.live_state == "live"
              and item.live is not None and item.live.title in admitted_titles
              and item.actionable is True and item.hidden is False
              and item.live.visible is True]
    if len(popups) != 1:
        raise AcceptanceError(
            "VM action requires one live paging-volume popup whose current title "
            f"is an admitted mounted volume; found {len(popups)}")
    popup = popups[0]
    nonce = snap.raw.get("nonce")
    ticks = snap.raw.get("ticks")
    if not isinstance(nonce, str) or not nonce or not isinstance(ticks, int) or ticks < 0:
        raise AcceptanceError("VM action requires a nonempty nonce and nonnegative integer ticks")
    return {
        "snapshot": snap, "window": front, "onItem": on, "offItem": off,
        "popupItem": popup, "state": "on" if on.value == 1 else "off",
        "popupTitle": popup.live.title, "nonce": nonce, "ticks": ticks,
    }


def memory_control_receipt(controls: dict[str, object]) -> dict[str, object]:
    """Persist only serializable provenance from an authenticated control read."""
    def item_record(item):
        return {"index": item.index, "title": item.live.title,
                "value": item.value, "rect": [item.rect.left, item.rect.top,
                                               item.rect.right, item.rect.bottom]}
    return {
        "state": controls["state"], "popupTitle": controls["popupTitle"],
        "nonce": controls["nonce"], "ticks": controls["ticks"],
        "on": item_record(controls["onItem"]),
        "off": item_record(controls["offItem"]),
        "popup": item_record(controls["popupItem"]),
    }


def wait_memory_controls(ui_dir: Path, proc: subprocess.Popen[str], *,
                         system_volume: str, exchange_volume: str,
                         predicate, timeout: float = 20.0):
    """Wait for a fresh authenticated Memory state satisfying ``predicate``."""
    deadline = time.monotonic() + timeout
    last_error: Exception | None = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            controls = memory_921_controls(
                uidump.snapshot(ui_dir, timeout=min(3.0, deadline - time.monotonic())),
                system_volume=system_volume, exchange_volume=exchange_volume)
            if predicate(controls):
                return controls
            last_error = AcceptanceError(
                f"state={controls['state']} popup={controls['popupTitle']!r}")
        except (TimeoutError, OSError, AcceptanceError) as exc:
            last_error = exc
        time.sleep(0.3)
    raise AcceptanceError(f"Memory controls did not reach the required state: {last_error}")


def enable_vm_921(vnc: Vnc, ui_dir: Path, proc: subprocess.Popen[str],
                  work: Path, *, system_volume: str,
                  exchange_volume: str, run_dir: Path | None = None,
                  review_dir: Path | None = None,
                  review_timeout: float = 120.0) -> dict[str, object]:
    """Require the private paging volume and request VM On, with fresh confirmation."""
    initial_snap = calibrate_memory_921_open(
        vnc, ui_dir, proc, system_volume=system_volume)
    initial = memory_921_controls(
        initial_snap, system_volume=system_volume, exchange_volume=exchange_volume)
    evidence: dict[str, object] = {"before": memory_control_receipt(initial), "actions": []}
    evidence_path = work / "memory-921-enable.json"

    def persist() -> None:
        evidence_path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")

    persist()

    if initial["popupTitle"] != exchange_volume:
        if review_dir is None or run_dir is None:
            raise VmSelectionUnavailable(
                "paging-volume popup is not already FileMappingProbe; provide an "
                "immutable held-menu review channel or no selection input is sent")
        popup = initial["popupItem"]
        selection_action: dict[str, object] = {
            "action": "selectPagingVolume",
            "currentTitle": initial["popupTitle"],
        }
        evidence["actions"].append(selection_action)
        reviewed_held_menu_select(
            vnc,
            origin_bounds=(popup.rect.left, popup.rect.top,
                           popup.rect.right, popup.rect.bottom),
            role="paging-volume-menu-held", target_label=exchange_volume,
            semantic_nonce=str(initial["nonce"]), frame_seq=int(initial["ticks"]),
            epoch=0, run_dir=run_dir, review_dir=review_dir,
            timeout=review_timeout, action=selection_action, persist=persist)
        selected = wait_memory_controls(
            ui_dir, proc, system_volume=system_volume,
            exchange_volume=exchange_volume,
            predicate=lambda row: row["popupTitle"] == exchange_volume
                                  and row["nonce"] != initial["nonce"]
                                  and row["ticks"] >= initial["ticks"])
        selection_action["confirmed"] = True
        selection_action["confirmedNonce"] = selected["nonce"]
        selection_action["confirmation"] = memory_control_receipt(selected)
        persist()
    else:
        selected = initial
        evidence["actions"].append({"action": "pagingVolumeAlreadySelected",
                                    "authenticated": exchange_volume})

    if selected["state"] != "on":
        on = selected["onItem"]
        evidence["actions"].append({"action": "requestVirtualMemoryOn",
                                    "derivedRect": list(memory_control_receipt(selected)["on"]["rect"]),
                                    "inputStatus": "ABOUT_TO_SEND", "confirmed": False})
        persist()
        try:
            vnc.click_when_converged(*on.rect.center)
        except Exception:
            evidence["actions"][-1]["inputStatus"] = "UNKNOWN_IF_SENT"
            persist()
            raise
        evidence["actions"][-1]["inputStatus"] = "SENT"
        persist()
        confirmed = wait_memory_controls(
            ui_dir, proc, system_volume=system_volume,
            exchange_volume=exchange_volume,
            predicate=lambda row: row["state"] == "on"
                                  and row["popupTitle"] == exchange_volume
                                  and row["nonce"] != selected["nonce"])
    else:
        evidence["actions"].append({"action": "virtualMemoryAlreadyOn",
                                    "authenticated": True})
        # Even an already-On state needs a second independently serviced dump.
        # Reusing the initial frame would turn one stale observation into both
        # the precondition and the positive confirmation.
        confirmed = wait_memory_controls(
            ui_dir, proc, system_volume=system_volume,
            exchange_volume=exchange_volume,
            predicate=lambda row: row["state"] == "on"
                                  and row["popupTitle"] == exchange_volume
                                  and row["nonce"] != selected["nonce"]
                                  and row["ticks"] >= selected["ticks"])
    evidence["pendingOn"] = memory_control_receipt(confirmed)
    for action in evidence["actions"]:
        if action["action"] == "requestVirtualMemoryOn":
            action["confirmed"] = True
    if confirmed["state"] != "on" or confirmed["popupTitle"] != exchange_volume:
        raise AcceptanceError("fresh Memory receipt did not confirm VM On on exchange volume")
    persist()
    return evidence


def calibrate_memory_921_open(vnc: Vnc, ui_dir: Path,
                              proc: subprocess.Popen[str], *, system_volume: str):
    """Open and authenticate Memory without closing it (shared action helper)."""
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    uidump.finder_open_and_wait(vnc, ui_dir, system_volume, timeout=20.0,
                                alive=lambda: proc.poll() is None)
    uidump.finder_open_and_wait(vnc, ui_dir, "System Folder",
                                parent_title=system_volume, timeout=20.0,
                                alive=lambda: proc.poll() is None)
    uidump.finder_open_and_wait(vnc, ui_dir, "Control Panels",
                                parent_title="System Folder", timeout=20.0,
                                alive=lambda: proc.poll() is None)
    before = uidump.snapshot(ui_dir, timeout=10.0)
    old = before.front_window()
    old_ptr = vm_gate.window_ptr(before, old) if old is not None else None
    vnc.key("esc")
    uidump.finder_open(vnc, "Memory")
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline and proc.poll() is None:
        candidate = uidump.snapshot(ui_dir, timeout=5.0)
        front = candidate.front_window()
        new_ptr = vm_gate.window_ptr(candidate, front) if front is not None else None
        if (candidate.raw.get("sysVersion") == "9.2.1" and front is not None
                and "Memory" in front.title and front.visible and front.active
                and not front.suspect and not candidate.modal_active
                and old_ptr is not None and new_ptr is not None and new_ptr != old_ptr):
            return candidate
        time.sleep(0.3)
    raise AcceptanceError("9.2.1 Memory panel did not replace Control Panels")


def request_semantic_restart_921(vnc: Vnc, ui_dir: Path,
                                 proc: subprocess.Popen[str], *, confirm,
                                 evidence_path: Path | None = None,
                                 run_dir: Path | None = None,
                                 review_dir: Path | None = None,
                                 review_timeout: float = 120.0) -> dict[str, object]:
    """Request Restart only through a current-release semantic command binding.

    UIDUMP exposes Finder's menu inventory but not row geometry.  The existing
    drag helper is pinned to 9.2.2 coordinates, so 9.2.1 may use only a live
    command-key binding.  If Finder publishes no binding, stop before input.
    """
    snap = uidump.snapshot(ui_dir, timeout=10.0)
    front = snap.front_window()
    if not (snap.raw.get("sysVersion") == "9.2.1" and front is not None
            and front.active and front.visible and not front.is_dialog
            and (front.role == "desktop" or front.title == "Desktop")
            and not snap.modal_active and snap.menu_bar is not None):
        raise VmSelectionUnavailable(
            "Restart lacks an authenticated active 9.2.1 Finder state; no input was sent")
    try:
        restart = uidump.find_menu_item(snap, "Restart", menu="Special")
    except AssertionError as exc:
        raise VmSelectionUnavailable(
            f"9.2.1 Finder did not publish Special -> Restart: {exc}; no input was sent") from exc
    if not restart.enabled:
        raise VmSelectionUnavailable(
            "9.2.1 Finder Special -> Restart is disabled; no input was sent")
    action = {"menu": "Special", "item": "Restart", "commandKey": restart.cmd_key,
              "confirmed": False}

    def persist() -> None:
        if evidence_path is not None:
            evidence_path.write_text(json.dumps(action, indent=2, sort_keys=True) + "\n")

    if isinstance(restart.cmd_key, str) and len(restart.cmd_key) == 1:
        action.update(input="semantic-command-key", inputStatus="ABOUT_TO_SEND")
        persist()
        try:
            vnc.key(f"super-{restart.cmd_key.lower()}")
        except Exception:
            action["inputStatus"] = "UNKNOWN_IF_SENT"
            persist()
            raise
        action["inputStatus"] = "SENT"
        persist()
    else:
        raw_menus = getattr(snap.menu_bar, "menus", [])
        menus = raw_menus if isinstance(raw_menus, (list, tuple)) else []
        specials = [menu for menu in menus
                    if menu.title == "Special" and menu.enabled]
        menu = specials[0] if len(specials) == 1 else None
        # menuLeft identifies only the title's left edge. MenuInfo width/height
        # describe the dropped content, not the title, so they cannot safely
        # manufacture the mouseDown origin. A future serializer must publish
        # an authenticated titleRect before this path may use held review.
        title_rect = getattr(menu, "title_rect", None) if menu is not None else None
        if (review_dir is None or run_dir is None or menu is None
                or title_rect is None):
            raise VmSelectionUnavailable(
                "9.2.1 Restart has no command binding; a reviewed held gesture "
                "requires one semantic Special menu plus an authenticated menuTitleRect. "
                "menuLeft alone and MenuInfo content width are insufficient; no title "
                "coordinate was guessed and no input was sent")
        nonce = snap.raw.get("nonce")
        ticks = snap.raw.get("ticks")
        if not isinstance(nonce, str) or not nonce or \
                not isinstance(ticks, int) or ticks < 0:
            raise VmSelectionUnavailable(
                "9.2.1 Restart held-menu review lacks a fresh nonce/tick identity; "
                "no input was sent")
        reviewed_held_menu_select(
            vnc, origin_bounds=(title_rect.left, title_rect.top,
                                title_rect.right, title_rect.bottom),
            role="special-menu-held", target_label="Restart",
            semantic_nonce=nonce, frame_seq=ticks, epoch=0,
            run_dir=run_dir, review_dir=review_dir, timeout=review_timeout,
            action=action, persist=persist)
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline and proc.poll() is None:
        if confirm():
            action["confirmed"] = True
            persist()
            return action
        time.sleep(0.05)
    raise AcceptanceError("semantic 9.2.1 Restart command did not produce an authentic RESET")


def restart_after_vm_enable(vnc: Vnc, ui_dir: Path, proc: subprocess.Popen[str],
                            boot_log: Path, *, port: int, system_volume: str,
                            exchange_volume: str, work: Path, run_dir: Path,
                            expected_emu_pid: int, initial_nonce: str,
                            pending_nonce: str,
                            review_dir: Path | None = None,
                            review_timeout: float = 120.0):
    """Perform an authentic same-PID Restart and prove persisted VM On state."""
    before = boot_log.read_text(errors="replace")
    reset_count = before.count("[CUDA] authentic guest RESET acknowledged")
    ready_count = before.count("[READY]")
    vnc.key("super-q")
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)

    def reset_began() -> bool:
        return (boot_log.read_text(errors="replace").count(
            "[CUDA] authentic guest RESET acknowledged") > reset_count)

    restart_action = request_semantic_restart_921(
        vnc, ui_dir, proc, confirm=reset_began,
        evidence_path=work / "memory-921-restart-action.json",
        run_dir=run_dir, review_dir=review_dir,
        review_timeout=review_timeout)
    deadline = time.monotonic() + 180.0
    restarted = None
    while time.monotonic() < deadline and proc.poll() is None:
        text = boot_log.read_text(errors="replace")
        if (text.count("[READY]") > ready_count
                and text.rfind("[SYSV] osVersion=0x0921")
                    > text.find("[CUDA] authentic guest RESET acknowledged", len(before))):
            restarted = text
            break
        time.sleep(0.3)
    if restarted is None:
        raise AcceptanceError("authentic Restart did not return the same private guest to 9.2.1 Finder")
    after_pid = exact_lease_pid(run_dir)
    if after_pid != expected_emu_pid:
        raise AcceptanceError(
            f"authentic Restart changed lease emulator ownership: {expected_emu_pid} -> {after_pid}")
    vnc.close(shutdown_reactor=False)
    if not run_newworld.wait_for_socket(port, 20.0):
        raise AcceptanceError("same-owner VNC endpoint did not survive authentic Restart")
    vnc = Vnc(port=port)
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    post_snap = calibrate_memory_921_open(
        vnc, ui_dir, proc, system_volume=system_volume)
    post = memory_921_controls(
        post_snap, system_volume=system_volume, exchange_volume=exchange_volume)
    if post["nonce"] in {initial_nonce, pending_nonce}:
        raise AcceptanceError("post-Restart Memory receipt reused an earlier nonce")
    receipt = memory_control_receipt(post)
    (work / "memory-921-post-restart.json").write_text(
        json.dumps(receipt, indent=2, sort_keys=True) + "\n")
    if post["state"] != "on" or post["popupTitle"] != exchange_volume:
        raise AcceptanceError("post-Restart Memory state did not preserve VM On on exchange volume")
    vnc.key("super-q")
    shared_gate.finder_focus_desktop(vnc, ui_dir, proc)
    final_text = boot_log.read_text(errors="replace")
    actual_reset_count = final_text.count("[CUDA] authentic guest RESET acknowledged")
    actual_ready_count = final_text.count("[READY]")
    if actual_reset_count <= reset_count or actual_ready_count <= ready_count:
        raise AcceptanceError("post-Restart parsed lifecycle totals did not advance")
    return vnc, {
        "restartAction": restart_action,
        "emuPidBefore": expected_emu_pid, "emuPidAfter": after_pid,
        "sameLeaseEmulator": after_pid == expected_emu_pid,
        "resetReceiptsBefore": reset_count, "resetReceiptsAfter": actual_reset_count,
        "readyReceiptsBefore": ready_count, "readyReceiptsAfter": actual_ready_count,
        "postRestart": receipt,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--system", type=Path, required=True,
                        help="disk-ata-921 source; read-only to this harness")
    parser.add_argument("--exchange", type=Path, required=True,
                        help="APM/HFS data disk containing FileMappingProbe")
    parser.add_argument("--volume", required=True,
                        help="exact Finder and stopped-HFS target volume name")
    parser.add_argument("--hfs-ordinal", type=int,
                        help="HFS ordinal; omitted derives a unique volume match")
    parser.add_argument("--vm-calibrate", action="store_true",
                        help="capture 9.2.1 Memory UI and stop before any VM control click")
    parser.add_argument("--vm-enable", action="store_true",
                        help=("require the authenticated paging popup already name the private "
                              "FileMappingProbe volume, request VM On, authenticate Restart "
                              "persistence, then run acceptance"))
    parser.add_argument(
        "--writable-installed-system", action="store_true",
        help=("admit only a writable, driver-backed, >=2 GiB installed primary for "
              "--vm-calibrate/--vm-enable; default calibration remains locked "
              "disk-ata-921 only"))
    parser.add_argument("--system-volume", default="Mac OS 9.2.1",
                        help="exact Finder name of the locked primary for VM calibration")
    parser.add_argument("--work", type=Path,
                        help="retained evidence directory (default: a new /tmp directory)")
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument(
        "--menu-review-dir", type=Path,
        help=("operator channel for exact-frame held-menu review; absent means "
              "a nonselected popup or unbound Restart fails closed before selection"))
    parser.add_argument("--menu-review-timeout", type=float, default=120.0)
    args = parser.parse_args(argv)
    if args.hfs_ordinal is not None and args.hfs_ordinal < 1:
        parser.error("--hfs-ordinal must be positive")
    if args.vm_calibrate and args.vm_enable:
        parser.error("--vm-calibrate and --vm-enable are mutually exclusive")
    if args.writable_installed_system and not (args.vm_calibrate or args.vm_enable):
        parser.error("--writable-installed-system requires --vm-calibrate or --vm-enable")
    if args.vm_enable and not args.writable_installed_system:
        parser.error("--vm-enable requires --writable-installed-system")
    if args.menu_review_timeout <= 0:
        parser.error("--menu-review-timeout must be positive")
    work = (args.work or Path(tempfile.mkdtemp(prefix="ns1151-fmap-accept-"))).resolve()
    work.mkdir(parents=True, exist_ok=True)
    ui_dir = work / "ui"
    nvram_home = work / "nvram-home"
    ui_dir.mkdir(exist_ok=True)
    nvram_home.mkdir(exist_ok=True)
    result: dict[str, object] = {"schemaVersion": 1, "verdict": "INCONCLUSIVE"}
    source_system: Path | None = None
    source_exchange: Path | None = None
    source_hashes: dict[str, str] = {}
    proc: subprocess.Popen[str] | None = None
    reader = None
    boot_log: Path | None = None
    run_dir: Path | None = None
    vnc: Vnc | None = None
    selected_exchange: HfsPartition | None = None
    vm_enable_blocker: str | None = None

    def finish(verdict: str, reason: str, code: int) -> int:
        if source_system is not None and source_exchange is not None:
            final_hashes = {
                "systemSha256": sha256(source_system),
                "exchangeSha256": sha256(source_exchange),
            }
            result["sourceFinal"] = {
                **final_hashes,
                "systemUnchanged": final_hashes["systemSha256"] == source_hashes.get("system"),
                "exchangeUnchanged": final_hashes["exchangeSha256"] == source_hashes.get("exchange"),
            }
            if not (result["sourceFinal"]["systemUnchanged"]
                    and result["sourceFinal"]["exchangeUnchanged"]):
                verdict, reason, code = (
                    "FAIL", "source media changed despite private-clone ownership", 3)
        result.update(verdict=verdict, reason=reason)
        (work / "acceptance.json").write_text(
            json.dumps(result, indent=2, sort_keys=True) + "\n")
        print(f"{verdict}: {reason}\nevidence={work}", flush=True)
        return code

    def finish_after_launch(verdict: str, reason: str, code: int) -> int:
        """Tear down an owned launched guest before writing its verdict."""
        nonlocal vnc
        if proc is None or reader is None or run_dir is None or boot_log is None:
            return finish(verdict, reason, code)
        shutdown, _final_log = authentic_guest_shutdown(
            run_dir, proc, reader, vnc, boot_log)
        result["authenticShutdown"] = shutdown
        vnc = None
        if not shutdown["authenticated"]:
            verdict = "FAIL"
            reason = f"{reason}; guest teardown was not an authenticated clean shutdown"
            code = 3
        return finish(verdict, reason, code)

    try:
        source_system = args.system.expanduser().resolve(strict=True)
        source_exchange = args.exchange.expanduser().resolve(strict=True)
        source_hashes.update(system=sha256(source_system), exchange=sha256(source_exchange))
        system = work / "system-private.dsk"
        exchange = work / "exchange-private.dsk"
        result["sources"] = {
            "system": str(source_system), "systemSha256": source_hashes["system"],
            "exchange": str(source_exchange), "exchangeSha256": source_hashes["exchange"],
        }
        result["cloneMethod"] = {
            "system": private_clone(source_system, system),
            "exchange": private_clone(source_exchange, exchange),
        }
        if args.vm_calibrate or args.vm_enable:
            result["vmMedia"] = validate_vm_media(
                system, exchange, system_volume=args.system_volume,
                writable_installed_system=args.writable_installed_system)
            if args.writable_installed_system:
                provenance = validate_installed_memory(system)
                result["installedMemoryProvenance"] = provenance
                if provenance["status"] != "PASS":
                    raise AcceptanceError(str(provenance["reason"]))
        if not args.vm_calibrate:
            # This is the final exchange read before ownership passes to the guest.
            # Navigation and VM selection below use only this retained identity.
            partitions = hfs_partitions(exchange)
            selected_exchange = select_hfs_partition(
                partitions, args.volume, args.hfs_ordinal)
            result["exchangeVolumes"] = [part._asdict() for part in partitions]
            result["selectedExchange"] = {
                "volume": args.volume, "hfsOrdinal": selected_exchange.ordinal,
                "apmIndex": selected_exchange.apm_index,
                "startBlock": selected_exchange.start_block,
                "blockCount": selected_exchange.block_count,
            }
        command = build_command(
            system, exchange, ui_dir, nvram_home, args.timeout)
        result["command"] = command
        result["nvramOwner"] = str(nvram_home)
        proc = subprocess.Popen(
            command, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, bufsize=1, env=acceptance_subprocess_env(),
        )
        reader = run_newworld.OutputReader(proc)
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=20.0)
        if boot_log is None:
            return finish("INCONCLUSIVE", "slot wrapper did not publish a boot log", 4)
        run_dir = boot_log.parent
        result["runDir"] = str(run_dir)
        text, ready_at = run_newworld.wait_for_text(
            boot_log, "[READY]", min(args.timeout, 180), proc)
        if ready_at is None or "[SYSV] osVersion=0x0921" not in text:
            return finish_after_launch(
                "FAIL", "private 9.2.1 system did not reach Finder READY", 3)

        prefs = run_dir / "prefs"
        port_text = newworld.pref_value(prefs, "vncport")
        port = int(port_text) if port_text and port_text.isdigit() else 0
        if port <= 0 or not run_newworld.wait_for_socket(port, 15.0):
            return finish_after_launch(
                "INCONCLUSIVE", "slot-owned VNC listener was not available", 4)
        vnc = Vnc(port=port)
        try:
            snap = uidump.snapshot(ui_dir, timeout=10.0)
        except (TimeoutError, OSError) as exc:
            return finish_after_launch(
                "INCONCLUSIVE", f"initial 9.2.1 UIDUMP was unavailable: {exc}", 4)
        if snap.raw.get("sysVersion") != "9.2.1":
            return finish_after_launch(
                "FAIL", "UIDUMP did not authenticate the 9.2.1 Finder", 3)
        calibration_only = args.vm_calibrate
        if calibration_only:
            result["vmCalibration"] = calibrate_memory_921(
                vnc, ui_dir, proc, work, args.system_volume)
            post_launch = None
            owned_modal = False
        else:
            if selected_exchange is None:
                raise AcceptanceError("prelaunch exchange identity was not retained")
            if args.vm_enable:
                try:
                    result["vmEnable"] = enable_vm_921(
                        vnc, ui_dir, proc, work, system_volume=args.system_volume,
                        exchange_volume=args.volume, run_dir=run_dir,
                        review_dir=args.menu_review_dir,
                        review_timeout=args.menu_review_timeout)
                    vm_enable_initial = result["vmEnable"]["before"]
                    vm_enable_pending = result["vmEnable"]["pendingOn"]
                    emu_pid_before_restart = exact_lease_pid(run_dir)
                    vnc, result["vmRestart"] = restart_after_vm_enable(
                        vnc, ui_dir, proc, boot_log, port=port,
                        system_volume=args.system_volume, exchange_volume=args.volume,
                        work=work, run_dir=run_dir,
                        expected_emu_pid=emu_pid_before_restart,
                        initial_nonce=str(vm_enable_initial["nonce"]),
                        pending_nonce=str(vm_enable_pending["nonce"]),
                        review_dir=args.menu_review_dir,
                        review_timeout=args.menu_review_timeout)
                except (AcceptanceError, TimeoutError, OSError, AssertionError) as exc:
                    vm_enable_blocker = str(exc)
                    lifecycle_artifacts = {}
                    for name in ("memory-921-enable.json",
                                 "memory-921-restart-action.json",
                                 "memory-921-post-restart.json"):
                        artifact = work / name
                        if artifact.is_file():
                            lifecycle_artifacts[name] = str(artifact)
                    result["vmEnableBlocker"] = {
                        "status": "INCONCLUSIVE", "reason": vm_enable_blocker,
                        "popupSelectionInputSent": False,
                        "lifecycleArtifacts": lifecycle_artifacts,
                    }
                    # Best-effort normal CDEV quit is cleanup only. The common
                    # lease-scoped SIGUSR1 path below owns authentic shutdown and
                    # acceptance.json is not written until its markers are checked.
                    try:
                        vnc.key("super-q")
                    except Exception as cleanup_exc:
                        result["vmEnableBlocker"]["cdevQuitError"] = repr(cleanup_exc)
            if vm_enable_blocker is None:
                open_exchange_volume(vnc, ui_dir, proc, args.volume)
                # The probe has no window by design.  This is an authentic Finder open
                # request; the stopped disk receipt below is the launch/result authority.
                uidump.finder_open(vnc, APP_NAME)
                result["launchRequest"] = {"volume": args.volume, "application": APP_NAME}
            post_launch = None
            owned_modal = False
        launch_deadline = time.monotonic() + 10.0
        while (not calibration_only and vm_enable_blocker is None
               and time.monotonic() < launch_deadline):
            if proc.poll() is not None:
                return finish("FAIL", "emulator exited after the Finder launch request", 3)
            try:
                post_launch = uidump.snapshot(ui_dir, timeout=3.0)
            except (TimeoutError, OSError):
                time.sleep(0.3)
                continue
            if visible_front_modal(post_launch):
                evidence = persist_snapshot(post_launch, work, "post-launch-modal")
                vnc.capture(str(work / "post-launch-modal.png"))
                evidence["screenshot"] = str(work / "post-launch-modal.png")
                owned_modal = probe_modal_owned(boot_log.read_text(errors="replace"))
                evidence["probeOwned"] = owned_modal
                result["postLaunchModal"] = evidence
                if not owned_modal:
                    return finish_after_launch(
                        "INCONCLUSIVE",
                        "visible post-launch modal was not authenticated to FileMappingProbe; "
                        "refusing modal-specific input",
                        4,
                    )
                cleared = dismiss_owned_probe_modal(vnc, ui_dir, proc)
                if cleared is not None:
                    result["postModalCleanup"] = persist_snapshot(
                        cleared, work, "post-modal-cleanup")
                break
            time.sleep(0.3)
        if post_launch is not None and "postLaunchModal" not in result:
            result["postLaunchState"] = persist_snapshot(
                post_launch, work, "post-launch-state")

        shutdown_evidence, final_log = authentic_guest_shutdown(
            run_dir, proc, reader, vnc, boot_log)
        result["authenticShutdown"] = shutdown_evidence
        vnc = None
        if not shutdown_evidence["authenticated"]:
            result.update(
                wrapperExit=shutdown_evidence["wrapperExit"],
                missingLifecycleMarkers=shutdown_evidence["missingMarkers"])
            return finish("FAIL", "guest lifecycle did not end in authentic clean shutdown", 3)

        if calibration_only:
            return finish(
                "INCONCLUSIVE",
                "9.2.1 Memory calibration captured without changing Virtual Memory; "
                "derive and review the unique live controls before an enable arm",
                4,
            )

        if vm_enable_blocker is not None:
            return finish(
                "INCONCLUSIVE",
                f"VM paging-volume selection is not semantically available: {vm_enable_blocker}",
                4,
            )

        if owned_modal:
            return finish(
                "FAIL",
                "FileMappingProbe presented an authenticated modal before writing its receipt; "
                "modal evidence retained and lifecycle cleaned up authentically",
                3,
            )

        receipt_path = work / "File-Mapping-Probe-Receipt.txt"
        if selected_exchange is None:
            raise AcceptanceError("stopped receipt lacks a prelaunch exchange identity")
        receipt_artifact = stopped_hfs_copy(
            exchange, receipt_path, volume=args.volume, hfs_ordinal=args.hfs_ordinal,
            expected=selected_exchange)
        result["receiptArtifact"] = receipt_artifact
        result["exchangeHfsOrdinal"] = receipt_artifact["hfsOrdinal"]
        parsed = _receipt.parse_receipt(receipt_path.read_text(encoding="ascii"))
        result["receipt"] = parsed
        result["receiptSha256"] = receipt_artifact["sha256"]
        result["exchangeFinalSha256"] = sha256(exchange)
        vm_observer = qualify_vm_terminal(final_log)
        result["organicVmObserver"] = vm_observer
        if parsed["verdict"] != "PASS":
            return finish("FAIL", f"guest File Mapping probe failed at {parsed['stage']}", 3)
        if parsed["vm_err"] != 0 or parsed["vm_raw"] != 0x3F:
            return finish("FAIL", "probe PASS lacked organic Gestalt('vm  ')=0x3f", 3)
        if not vm_observer["exactVm3f"]:
            return finish(
                "INCONCLUSIVE",
                "disk PASS lacked one complete stable File Mapping terminal with exact vm=0x3f",
                4,
            )
        return finish("PASS", "organic vm=0x3f and guest File Mapping receipt validated", 0)
    except Exception as exc:
        result["exception"] = repr(exc)
        result["traceback"] = traceback.format_exc()
        if (proc is not None and proc.poll() is None and reader is not None
                and run_dir is not None and boot_log is not None):
            return finish_after_launch(
                "INCONCLUSIVE", f"acceptance harness error: {exc}", 4)
        return finish("INCONCLUSIVE", f"acceptance harness error: {exc}", 4)
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        if proc is not None and proc.poll() is None:
            if run_dir is not None:
                try:
                    os.kill(exact_lease_pid(run_dir), signal.SIGTERM)
                except (OSError, AcceptanceError):
                    pass
            try:
                proc.wait(timeout=20.0)
            except subprocess.TimeoutExpired:
                print("WARNING: exact lease process did not stop; use ss-reap.sh for this lease",
                      file=sys.stderr)


if __name__ == "__main__":
    raise SystemExit(main())
