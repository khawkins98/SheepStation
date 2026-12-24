"""Stage module extracted from run_native_atapi_install.py (#98 5C / #156)."""
from __future__ import annotations

import hashlib
import json
import math
import os
import re
import signal
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from contextlib import ExitStack
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, BinaryIO, Callable

from PIL import Image, ImageChops, ImageStat

from sse2e import (
    fast_path,
    guest_software_update,
    install_ownership,
    install_patch_receipt,
    install_stall,
    jit_native_map,
    native_nvram,
    newworld,
    session,
    shutdown_wait,
    uidump,
)
from sse2e import modal_alert as uidump_modal_alert
from sse2e.console_frame import RpcConsole
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e.session import powerdown_ack_count, reset_ack_count
from sse2e.vnc import Vnc


from sse2e.install_evidence import (
    INSTALLER_BOOT_TIMEOUT, SNAPSHOT_TIMEOUT, SYSV_WAIT_TIMEOUT, _n,
    installer_copy_failure_outcome, write_installer_copy_stage_result, installer_copy_generation, LifecycleObservations, INSTALLER_RUNDIR_RECORDS, INSTALLER_RUN_EVIDENCE, installer_lease_emulator, open_installer_record, InstallerBootLogPin, installer_ata_ring_receipt, retain_installer_run_evidence, bind_installer_ata_ring, remember_installer_launch, installer_patch_failure, retain_pending_installer_evidence, run_installer_copy_stage, JourneyError, JourneyInconclusive, InstallerLeaseRefusal, JourneyUnmeasured, UNMEASURED_EXIT, REFUSAL_FILE_ENV, REFUSAL_NONCE_ENV, LOAD_REFUSAL_STATE, write_unmeasured_refusal, GuestRelease, GUEST_RELEASES, guest_release, native_install_witness, resolve_native_install_arm, installer_launch_config, validate_source_iso, SHADOW_SUMMARY_RE, MMIO_SITE_SUMMARY_RE, MMIO_SITE_EA_RE, MMIO_SITE_DIRECT_SUMMARY_RE, parse_invalidation_shadow_summary, parse_mmio_site_census, parse_mmio_site_direct, sha256, authenticate_921_drive_selection, authenticate_921_source_control, fresh_work_dir, immutable_file_identity, immutable_file_snapshot, clone_prepared_target, validate_no_target_control_receipt, validate_after_select_receipt, validate_after_info_receipt, recent_modal_app_event, classify_post_info_sample, advance_post_info_convergence, validate_license_decision_receipt, parse_usb_button_transitions, EXACT_ZERO_ACTION_USB, write_owned_usb_baseline, produce_license_decision_usb_evidence, validate_owned_usb_baseline, validate_single_usb_button_transition, held_decision_failure_reason, retained_sample_truth, held_frame_crops, has_installer_menu, bind_held_frame, exact_921_welcome, validate_held_disagree_control, own_control_bundle, recheck_owned_control_bundle,
)
from sse2e.install_lifecycle import raw_pointer, stopped_target_evidence
PRESTART_SOURCE_SHA256 = \
    "3c959c53532f7e2991da39885a05a2e661d98997edfdfe996c31bc670a7c90bf"
PRESTART_CALIBRATION_SHA256 = \
    "9b7bf47d70f7f18921357fec5180b1e5a612ebecf57bf66a85c287a608ac6433"
PRESTART_CROPS = {
    "header": "0ec4dee3155d9795077542b5ec559de790726a3d095d9927aed2116486d8803e",
    "page": "0f82c1c31b6a7dfac0e786b8c534c8fa2c93df49f62701bdb5e217fc5422ac75",
    "welcomeContent": "2f15267e8a9503ae47949e801094fa800cbeeecc4b2761adc962119436188410",
}
PRESTART_DISAGREE_HASHES = {
    "receipt": "514155d27372307055b5ee98a039418aba033612033a077606399f0158582297",
    "frame-1.json": "420a7e5ebdd0dd9f631a4e3bb7c94e87cd3a941573045c8295a7220290df1ae8",
    "frame-1.png": "4b45b13ae4582477767d812c98ae55a2469354ec318455aa1b3a172599e53c4e",
    "frame-2.json": "cef90271fc916ffd67e3604bf14c9815d24961f1b2988628561ad643dc3f42ed",
    "frame-2.png": "4b45b13ae4582477767d812c98ae55a2469354ec318455aa1b3a172599e53c4e",
    "baseline.log": "7962f30c8ac2f66a34a4486f7ef88338043334121b08e5d1f5ca8b479edfcb68",
}
PRESTART_RUN_ARTIFACTS = {
    "stopped-layout.txt": ("installed-target-layout.txt",
        "8cb9c39bc434dba0968623905251de8962d7c63f4897526c96134f82bccfc4eb"),
    "host-exclusive.json": ("host-exclusive.json",
        "2cf169d36d0d946744ea1a39f085692b77dd3e6933af10cf5606998d7b2dd92b"),
    "boot.log": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/boot.log",
        "f095d3a9273e23d06e573fb292c54edfae2af2acf8a602cbc17f6cda7e88b119"),
    "launch": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/launch",
        "fb7bf9e9d744dd12d6a90fbc597b65a15e2707a0962cc807819f82b5383e5d6a"),
    "prefs": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/prefs",
        "f206e9b567c7da4c2e6882eec4c06b0739009a6489c3eabdffc64faae8d9b06f"),
    "verdict": ("/tmp/ss-slots/slot0/runs/20260830-063352.92509/verdict",
        "055b208941301a6a70b8e3540e24a7be0cba55d553911373a76a80421eeb5ce6"),
}


def _prestart_candidate_snapshots(source: Path, receipt: dict[str, object],
                                  *, require_banked_source: bool) -> list[dict[str, object]]:
    """Validate the candidate and snapshot every small file on which it relies."""
    post = receipt.get("postDecision") or {}
    usb = receipt.get("usbButtonTransitions") or {}
    admission = receipt.get("heldDisagreeControlAdmission") or {}
    exact_after = {**EXACT_ZERO_ACTION_USB, "in": 10, "out": 10,
                   "hostMotion": 16, "hostButtons": 10}
    exact_delta = {key: exact_after[key] - EXACT_ZERO_ACTION_USB[key]
                   for key in EXACT_ZERO_ACTION_USB}
    inventory = [(row.get("index"), row.get("type"), row.get("text"),
                  row.get("enabled"), row.get("actionable"), row.get("liveState"),
                  row.get("hidden"), row.get("rect"))
                 for row in post.get("inventory", [])]
    exact_inventory = [
        (1, "control", "", True, False, "live", False, [544, 1221, 560, 1349]),
        (2, "control", "", True, True, "live", False, [539, 121, 560, 141]),
        (3, "button", "Customize", True, True, "live", False, [78, 374, 178, 394]),
        (4, "button", "Options…", True, True, "live", False, [190, 374, 280, 394]),
        (5, "button", "Go Back", True, True, "live", False, [368, 374, 458, 394]),
        (6, "button", "Start", True, True, "live", False, [470, 374, 560, 394]),
    ]
    apm = receipt.get("targetClone", {}).get("stoppedLayout", {}).get("apm", [])
    event = post.get("modalZeroAppEvent") or {}
    parent = receipt.get("welcomeControlAdmission", {}).get("parentPtr")
    try:
        same_parent = int(event.get("window"), 16) == int(parent, 16)
    except (TypeError, ValueError):
        same_parent = False
    baseline = usb.get("baselineProvenance") or {}
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-held-agree-diagnostic" and
            receipt.get("guestRelease") == "921" and
            receipt.get("source", {}).get("sha256") == GUEST_RELEASES["921"].iso_sha256 and
            receipt.get("source", {}).get("unchanged") is True and
            post.get("verdict") == "CANDIDATE" and
            post.get("dialogPtrDisappeared") is True and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            usb.get("before") == EXACT_ZERO_ACTION_USB and
            usb.get("after") == exact_after and usb.get("delta") == exact_delta and
            usb.get("baselineValidation", {}).get("status") == "VERIFIED" and
            baseline.get("parsedTuple") == EXACT_ZERO_ACTION_USB and
            baseline.get("zeroActionLedger") == {"agree": 0, "disagree": 0,
                                                   "startOrInstall": 0, "retries": 0} and
            admission.get("verdict") == "VERIFIED_CONTROL" and
            admission.get("callerSha256") == _n().PRESTART_DISAGREE_HASHES["receipt"] and
            admission.get("postCleanupValidation") == "VERIFIED" and
            receipt.get("preparedTarget", {}).get("sourceUnchanged") is True and
            receipt.get("preparedTarget", {}).get("sourceIdentity", {}).get("sha256") ==
                "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7" and
            receipt.get("preparedTarget", {}).get("sourceIdentity", {}).get("size") == 2147483648 and
            receipt.get("targetClone", {}).get("afterIdentity", {}).get("sha256") ==
                "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c" and
            receipt.get("targetClone", {}).get("afterIdentity", {}).get("size") == 2147483648 and
            receipt.get("targetClone", {}).get("semanticLayoutPreserved") is True and
            len(apm) == 9 and sum("Apple_Driver_ATA" in row for row in apm) == 2 and
            any("6 Apple_HFS" in row and "1216  4193071" in row and
                "vol='untitled' blessed=2" in row for row in apm) and
            receipt.get("shutdown") == {"processStopped": True,
                                         "authenticPowerdown": True, "dumpDone": True} and
            receipt.get("installerAtapi") == {"packet": 2255, "read10": 0,
                                               "read12": 2202, "blocks_read": 12712,
                                               "present": 1, "berr": 0} and
            inventory == exact_inventory and same_parent and
            event.get("frontApp") == "Mac OS Install" and event.get("modal") == 0 and
            event.get("title") == "Install Mac OS 9.2.1" and
            isinstance(event.get("ageTicks"), int) and 0 <= event["ageTicks"] <= 120):
        raise JourneyError("held-Agree receipt does not satisfy preStart calibration")

    frames = post.get("boundFrames")
    if not isinstance(frames, list) or len(frames) != 2:
        raise JourneyError("preStart calibration requires two bound frames")
    expected_frame_hashes = [
        ("7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
         "eb5debfc", 1586),
        ("1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
         "b658da2c", 1607),
    ]
    snapshots = []
    root_identity, root_bytes = immutable_file_snapshot(source)
    if require_banked_source and root_identity["sha256"] != PRESTART_SOURCE_SHA256:
        raise JourneyError("held-Agree receipt is not the banked 8Orlqd candidate")
    snapshots.append({"name": "candidate-receipt.json", "source": source,
                      "identity": root_identity, "bytes": root_bytes})
    for ordinal, (frame, expected) in enumerate(zip(frames, expected_frame_hashes,
                                                    strict=True), 1):
        raw_path, png_path = Path(frame["rawUidump"]), Path(frame["png"])
        raw_identity, raw_bytes = immutable_file_snapshot(raw_path)
        png_identity, png_bytes = immutable_file_snapshot(png_path)
        try:
            snap = _n().uidump.Snapshot(json.loads(raw_bytes))
        except (json.JSONDecodeError, KeyError, TypeError) as exc:
            raise JourneyError(f"invalid preStart UIDUMP: {exc}") from exc
        front = snap.front_window()
        actual_inventory = [(item.index, item.type, item.text, item.enabled,
                             item.actionable, item.live_state, item.hidden,
                             [item.rect.left, item.rect.top,
                              item.rect.right, item.rect.bottom]) for item in front.items] \
            if front is not None else []
        if (frame.get("ordinal") != ordinal or raw_identity["sha256"] != expected[0] or
                frame.get("rawSha256") != expected[0] or
                png_identity["sha256"] !=
                    "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb" or
                frame.get("pngSha256") != png_identity["sha256"] or
                frame.get("nonce") != expected[1] or snap.nonce != expected[1] or
                frame.get("ticks") != expected[2] or snap.raw.get("ticks") != expected[2] or
                frame.get("cropHashes") != _n().PRESTART_CROPS or
                held_frame_crops(png_path) != _n().PRESTART_CROPS or
                snap.modal_active or front is None or front.title != "Install Mac OS 9.2.1" or
                not front.active or not front.visible or front.is_dialog or
                (front.content_bounds.left, front.content_bounds.top,
                 front.content_bounds.right, front.content_bounds.bottom) !=
                    (66, 108, 572, 406) or
                (front.struct_bounds.left, front.struct_bounds.top,
                 front.struct_bounds.right, front.struct_bounds.bottom) !=
                    (60, 86, 579, 413) or
                not has_installer_menu(snap) or actual_inventory != exact_inventory):
            raise JourneyError("preStart bound frame differs from exact calibration")
        snapshots.extend((
            {"name": f"candidate-frame-{ordinal}.json", "source": raw_path,
             "identity": raw_identity, "bytes": raw_bytes},
            {"name": f"candidate-frame-{ordinal}.png", "source": png_path,
             "identity": png_identity, "bytes": png_bytes}))
    if not frames[1]["ticks"] > frames[0]["ticks"] or \
            frames[0]["nonce"] == frames[1]["nonce"]:
        raise JourneyError("preStart bound frames are not fresh and distinct")
    if {_n().PRESTART_CROPS["header"], _n().PRESTART_CROPS["page"]} & {
            "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514",
            "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11",
            "f20ac6806fa155dcb1e5cb1eb7786ced275e4749f469b3c913023f4785e580a0",
            "7ddcbdd6252d7ae3b489a75a229f05ea31743636f9b4a06e0b79f7201f16196c"}:
        raise JourneyError("preStart crops do not differ from prior license states")

    baseline_path = Path(baseline["ownedPath"])
    baseline_identity, baseline_bytes = immutable_file_snapshot(baseline_path)
    if (baseline_identity != baseline.get("ownedIdentity") or
            baseline_identity["sha256"] != _n().PRESTART_DISAGREE_HASHES["baseline.log"] or
            parse_usb_button_transitions(baseline_bytes.decode(errors="replace")) !=
            EXACT_ZERO_ACTION_USB):
        raise JourneyError("preStart Agree USB baseline differs")
    snapshots.append({"name": "candidate-baseline.log", "source": baseline_path,
                      "identity": baseline_identity, "bytes": baseline_bytes})

    owned_disagree = admission.get("ownedArtifacts")
    if not isinstance(owned_disagree, list) or \
            [row.get("name") for row in owned_disagree] != list(_n().PRESTART_DISAGREE_HASHES):
        raise JourneyError("preStart formal Disagree bundle is incomplete")
    for row in owned_disagree:
        path = Path(row["path"])
        identity, payload = immutable_file_snapshot(path)
        if identity != row.get("identity") or \
                identity["sha256"] != _n().PRESTART_DISAGREE_HASHES[row["name"]]:
            raise JourneyError("preStart formal Disagree artifact differs")
        snapshots.append({"name": f"disagree-{row['name']}", "source": path,
                          "identity": identity, "bytes": payload})
    run_root = Path(frames[0]["rawUidump"]).parent
    for name, (path_text, digest) in PRESTART_RUN_ARTIFACTS.items():
        path = run_root / path_text if not path_text.startswith("/") else Path(path_text)
        identity, payload = immutable_file_snapshot(path)
        if identity["sha256"] != digest:
            raise JourneyError(f"preStart run artifact differs: {name}")
        snapshots.append({"name": f"run-{name}", "source": path,
                          "identity": identity, "bytes": payload})
    return snapshots


def _write_owned_snapshot(destination: Path, row: dict[str, object]) -> dict[str, object]:
    out = destination / row["name"]
    with out.open("xb") as handle:
        handle.write(row["bytes"])
        handle.flush()
        os.fsync(handle.fileno())
    return {"name": row["name"], "path": str(out.resolve()),
            "identity": immutable_file_identity(out), "sourceIdentity": row["identity"]}


def produce_prestart_calibration(source: Path, caller_sha256: str,
                                 destination: Path) -> dict[str, object]:
    """Own and calibrate the exact candidate without authorizing Start.

    The producer receipt remains CANDIDATE.  This derived receipt verifies only
    the immutable pre-Start pixels/control geometry, preventing calibration from
    being mistaken for an install or acceptance result.
    """
    identity, data = immutable_file_snapshot(source)
    if identity["sha256"] != caller_sha256:
        raise JourneyError("held-Agree receipt differs from caller SHA-256")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid held-Agree receipt: {exc}") from exc
    snapshots = _prestart_candidate_snapshots(source, receipt, require_banked_source=True)
    media_specs = (
        (Path("/Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso"),
         GUEST_RELEASES["921"].iso_sha256),
        (Path(receipt["preparedTarget"]["sourceIdentity"]["path"]),
         "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7"),
        (Path(receipt["targetClone"]["afterIdentity"]["path"]),
         "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c"),
    )
    media_identities = []
    for path, expected in media_specs:
        media_identity = immutable_file_identity(path)
        if media_identity["sha256"] != expected:
            raise JourneyError("preStart media bytes differ from stopped receipt")
        media_identities.append(media_identity)
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    # Revalidate every producer only after all copies are durable.  This closes
    # the race where a coherent-looking bundle could combine two source states.
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("preStart source dependency changed during ownership transfer")
    if any(
            immutable_file_identity(path) != before
            for (path, _expected), before in zip(media_specs, media_identities, strict=True)):
        raise JourneyError("preStart media changed during calibration")
    calibration = {
        "verdict": "INCONCLUSIVE", "sourceVerdict": "CANDIDATE",
        "preStartCalibration": {"verdict": "VERIFIED_PRESTART_CALIBRATION",
            "startControl": {"index": 6, "rect": [470, 374, 560, 394],
                             "center": [515, 384], "actions": 0},
            "targetStatement": "Click Start to install Mac OS 9.2.1 on “untitled.”",
            "cropHashes": _n().PRESTART_CROPS},
        "sourceReceiptSha256": caller_sha256,
        "media": {"isoSha256": GUEST_RELEASES["921"].iso_sha256,
                  "preparedTargetSha256":
                      "ca17bd5f09c3c28acef0241fb412eb683bce1eab15f53d171ac92e70c2cecab7",
                  "stoppedTargetSha256":
                      "079da9cf0157ca27999e21fd94e7fe5f628e3d0afd90be378a65b2a16a8d1c6c",
                  "semanticLayoutPreserved": True,
                  "mediaBytesOwned": False,
                  "identityEvidenceOwned": True,
                  "productionBytesRevalidated": True,
                  "identities": media_identities},
        "sourceArtifactsSelfContained": True,
        "actions": {"agree": 1, "disagree": 0, "startOrInstall": 0, "retries": 0},
        "ownedArtifacts": owned,
        "noForge": "calibration owns observations; it performs no guest input or result write",
    }
    out = destination / "prestart-calibration.json"
    with out.open("x", encoding="utf-8") as handle:
        json.dump(calibration, handle, indent=2)
        handle.write("\n")
        handle.flush()
        os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result = dict(calibration)
    result["receiptPath"] = str(out.resolve())
    result["receiptSha256"] = sha256(out)
    if not recheck_prestart_calibration(out, result["receiptSha256"]):
        raise JourneyError("owned preStart calibration failed immediate recheck")
    return result


def recheck_prestart_calibration(path: Path, caller_sha256: str) -> bool:
    """Fail closed if the derived receipt or any owned byte has changed."""
    try:
        identity, data = immutable_file_snapshot(path)
        if identity["sha256"] != caller_sha256:
            return False
        receipt = json.loads(data)
        if not (receipt.get("verdict") == "INCONCLUSIVE" and
                receipt.get("sourceVerdict") == "CANDIDATE" and
                receipt.get("sourceReceiptSha256") == PRESTART_SOURCE_SHA256 and
                receipt.get("preStartCalibration", {}).get("verdict") ==
                    "VERIFIED_PRESTART_CALIBRATION" and
                receipt.get("preStartCalibration", {}).get("startControl", {}).get(
                    "actions") == 0 and
                receipt.get("actions", {}).get("startOrInstall") == 0 and
                receipt.get("sourceArtifactsSelfContained") is True and
                receipt.get("media", {}).get("mediaBytesOwned") is False and
                receipt.get("media", {}).get("identityEvidenceOwned") is True and
                receipt.get("media", {}).get("productionBytesRevalidated") is True and
                len(receipt.get("media", {}).get("identities", [])) == 3 and
                len(receipt.get("ownedArtifacts", [])) == 18):
            return False
        for row in receipt["ownedArtifacts"]:
            if immutable_file_identity(Path(row["path"])) != row["identity"]:
                return False
        expected = {
            "candidate-receipt.json": PRESTART_SOURCE_SHA256,
            "candidate-frame-1.json":
                "7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
            "candidate-frame-1.png":
                "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
            "candidate-frame-2.json":
                "1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
            "candidate-frame-2.png":
                "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
            "candidate-baseline.log": _n().PRESTART_DISAGREE_HASHES["baseline.log"],
            **{f"disagree-{name}": digest
               for name, digest in _n().PRESTART_DISAGREE_HASHES.items()},
            **{f"run-{name}": digest
               for name, (_path, digest) in PRESTART_RUN_ARTIFACTS.items()},
        }
        if ({row["name"]: row["identity"]["sha256"]
             for row in receipt["ownedArtifacts"]} != expected):
            return False
        return True
    except (OSError, StopIteration, KeyError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_prestart_calibration_bundle(path: Path,
                                         caller_sha256: str) -> dict[str, object]:
    """Snapshot the exact calibration and every dependency it owns.

    The validator owns the receipt schema rather than trusting a caller's label;
    neither its root bytes nor an owned dependency may differ.  The returned
    bytes let a live run take custody before launch.
    """
    identity, data = immutable_file_snapshot(path)
    if caller_sha256 != PRESTART_CALIBRATION_SHA256 or \
            identity["sha256"] != caller_sha256:
        raise JourneyError("preStart calibration differs from caller SHA-256")
    if not recheck_prestart_calibration(path, caller_sha256):
        raise JourneyError("preStart calibration bundle is INVALID")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid preStart calibration receipt: {exc}") from exc
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("sourceVerdict") == "CANDIDATE" and
            receipt.get("preStartCalibration", {}).get("verdict") ==
                "VERIFIED_PRESTART_CALIBRATION" and
            receipt.get("preStartCalibration", {}).get("startControl") == {
                "index": 6, "rect": [470, 374, 560, 394],
                "center": [515, 384], "actions": 0} and
            receipt.get("preStartCalibration", {}).get("cropHashes") == _n().PRESTART_CROPS and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            receipt.get("sourceArtifactsSelfContained") is True and
            receipt.get("media", {}).get("productionBytesRevalidated") is True):
        raise JourneyError("preStart calibration semantic contract differs")
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("preStart calibration owned dependency differs")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "sourcePath": str(path.resolve()),
            "receipt": receipt, "snapshots": snapshots}


def own_prestart_calibration_bundle(bundle: dict[str, object],
                                    artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"prestart-calibration-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"])
            handle.flush()
            os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "sourcePath": bundle["sourcePath"], "ownedArtifacts": owned}


def recheck_owned_prestart_calibration(provenance: dict[str, object]) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and
                    provenance.get("callerSha256") == PRESTART_CALIBRATION_SHA256 and
                    len(rows) == 19 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


ATA_SLAVE_BASELINE = {"slave_sel": 10, "absent_slave_cmd": 0, "slave_cmd": 67,
                      "identify": 5, "init_params": 2, "read": 48, "write": 4,
                      "sec_rd": 114, "sec_wr": 11, "berr": 0}
ATAPI_COPY_BASELINE = {"packet": 2255, "read10": 0, "read12": 2202,
                       "blocks_read": 12712, "present": 1, "berr": 0}
ONE_START_ATA_CONTROL = {"slave_sel": 9, "absent_slave_cmd": 0, "slave_cmd": 66,
                         "identify": 5, "init_params": 2, "read": 48, "write": 5,
                         "sec_rd": 114, "sec_wr": 20, "berr": 0}
ONE_START_ATAPI_CONTROL = {"packet": 2250, "read10": 0, "read12": 2197,
                           "blocks_read": 12706, "present": 1, "berr": 0}


def parse_ata_slave_summary(text: str) -> dict[str, int]:
    """Parse the anchored slave segment; master fields intentionally duplicate names."""
    lines = [line for line in text.splitlines() if line.startswith("[ATA] reads=")]
    if len(lines) != 1:
        raise JourneyError("expected exactly one final ATA summary")
    match = re.search(
        r"(?:^| )slave_sel=(\d+) absent_slave_cmd=(\d+) slave_cmd=(\d+) "
        r"identify=(\d+) init_params=(\d+) read=(\d+) write=(\d+) "
        r"sec_rd=(\d+) sec_wr=(\d+)(?: |$)", lines[0])
    berr = re.search(r"(?:^| )berr=(\d+) order=", lines[0])
    if match is None or berr is None:
        raise JourneyError("ATA summary lacks anchored slave geometry")
    names = ("slave_sel", "absent_slave_cmd", "slave_cmd", "identify",
             "init_params", "read", "write", "sec_rd", "sec_wr")
    return {**dict(zip(names, map(int, match.groups()), strict=True)),
            "berr": int(berr.group(1))}


def copy_io_delta(text: str, *,
                  ata_baseline: dict[str, int] = ATA_SLAVE_BASELINE,
                  atapi_baseline: dict[str, int] = ATAPI_COPY_BASELINE) -> dict[str, object]:
    ata = parse_ata_slave_summary(text)
    atapi_lines = [line for line in text.splitlines()
                   if line.startswith("[ATAPI-SHARED] reads=")]
    if len(atapi_lines) != 1:
        raise JourneyError("expected exactly one final ATAPI summary")
    atapi = {}
    for key in ("packet", "read10", "read12", "blocks_read", "present", "berr"):
        match = re.search(rf"(?:^| ){key}=(\d+)(?: |$)", atapi_lines[0])
        if match is None:
            raise JourneyError(f"ATAPI summary lacks {key}")
        atapi[key] = int(match.group(1))
    ata_delta = {key: ata[key] - ata_baseline[key] for key in ata_baseline}
    atapi_delta = {key: atapi[key] - atapi_baseline[key] for key in atapi_baseline}
    verified = bool(
        ata["absent_slave_cmd"] == 0 and ata["berr"] == 0 and
        atapi["present"] == 1 and atapi["berr"] == 0 and
        all(ata_delta[key] >= 0 for key in
            ("slave_sel", "slave_cmd", "identify", "init_params",
             "read", "write", "sec_rd", "sec_wr")) and
        all(atapi_delta[key] >= 0 for key in
            ("packet", "read10", "read12", "blocks_read")) and
        ata_delta["write"] > 0 and ata_delta["sec_wr"] > 0 and
        atapi_delta["blocks_read"] > 0 and
        atapi_delta["read10"] + atapi_delta["read12"] > 0 and
        atapi_delta["packet"] > 0)
    return {"verdict": "VERIFIED_COPY_IO" if verified else "INCONCLUSIVE",
            "baseline": {"ataSlave": ata_baseline, "atapi": atapi_baseline},
            "after": {"ataSlave": ata, "atapi": atapi},
            "delta": {"ataSlave": ata_delta, "atapi": atapi_delta}}


def exact_prestart_structure(snapshot) -> bool:
    front = snapshot.front_window()
    if front is None:
        return False
    inventory = [(item.index, item.type, item.text, item.enabled, item.actionable,
                  item.live_state, item.hidden,
                  [item.rect.left, item.rect.top, item.rect.right, item.rect.bottom])
                 for item in front.items]
    return bool(not snapshot.modal_active and front.title == "Install Mac OS 9.2.1" and
        front.active and front.visible and not front.is_dialog and
        (front.content_bounds.left, front.content_bounds.top,
         front.content_bounds.right, front.content_bounds.bottom) == (66, 108, 572, 406) and
        (front.struct_bounds.left, front.struct_bounds.top,
         front.struct_bounds.right, front.struct_bounds.bottom) == (60, 86, 579, 413) and
        has_installer_menu(snapshot) and
        inventory == [
            (1, "control", "", True, False, "live", False, [544, 1221, 560, 1349]),
            (2, "control", "", True, True, "live", False, [539, 121, 560, 141]),
            (3, "button", "Customize", True, True, "live", False, [78, 374, 178, 394]),
            (4, "button", "Options…", True, True, "live", False, [190, 374, 280, 394]),
            (5, "button", "Go Back", True, True, "live", False, [368, 374, 458, 394]),
            (6, "button", "Start", True, True, "live", False, [470, 374, 560, 394])])


def exact_prestart_snapshot(snapshot, png: Path) -> bool:
    """Keep the admitted two-frame pixel contract strict and cursor-positioned."""
    return exact_prestart_structure(snapshot) and held_frame_crops(png) == _n().PRESTART_CROPS


PRESTART_CURSOR_COMPONENTS = (
    ("oldPageCursor", (454, 311, 465, 327), 97,
     "f5f04ea033e46637f32ee31c83c119552aeb02a96531fb2c9e05d9c1ff3984f1"),
    ("newStartCursor", (510, 378, 521, 394), 83,
     "89c4abae69fcfb96dca166acb66f6fa7d14c8abff21821a66474e32fb4fe74ac"),
)
PRESTART_CLOCK_BOX = (449, 5, 473, 14)
PRESTART_MASKED_FRAME_SHA256 = \
    "2f646df19a41c200a2b6ae0fb5b2010d7e7841d6d08643cf3c41ef8facb6eaef"


def prestart_masked_frame_sha256(frame: Image.Image) -> str:
    masked = frame.convert("RGB").copy()
    for _name, box, _count, _digest in PRESTART_CURSOR_COMPONENTS:
        masked.paste((0, 0, 0), box)
    masked.paste((0, 0, 0), PRESTART_CLOCK_BOX)
    return hashlib.sha256(masked.tobytes()).hexdigest()


def validate_prestart_cursor_relocation(reference: Path,
                                        prepress: Path) -> dict[str, object]:
    """Prove exact cursor relocation while excluding only the calibrated menu clock."""
    with Image.open(reference) as handle:
        before = handle.convert("RGB")
    with Image.open(prepress) as handle:
        after = handle.convert("RGB")
    if before.size != (640, 480) or after.size != (640, 480):
        raise JourneyError("preStart cursor-relocation frames are not exact 640x480")
    difference = ImageChops.difference(before, after)
    difference_sha256 = hashlib.sha256(difference.tobytes()).hexdigest()
    changed = [(x, y) for y in range(480) for x in range(640)
               if difference.getpixel((x, y)) != (0, 0, 0)]
    components = []
    admitted = set()
    for name, box, expected_count, expected_digest in PRESTART_CURSOR_COMPONENTS:
        left, top, right, bottom = box
        points = [(x, y) for x, y in changed
                  if left <= x < right and top <= y < bottom]
        if not points:
            actual_box = None
        else:
            actual_box = (min(x for x, _y in points), min(y for _x, y in points),
                          max(x for x, _y in points) + 1,
                          max(y for _x, y in points) + 1)
        component_digest = hashlib.sha256(difference.crop(box).tobytes()).hexdigest()
        if (len(points) != expected_count or actual_box != box or
                component_digest != expected_digest):
            raise JourneyError(f"preStart {name} cursor component differs")
        admitted.update(points)
        components.append({"name": name, "box": list(box),
                           "changedPixels": len(points),
                           "differenceSha256": component_digest})
    clock_left, clock_top, clock_right, clock_bottom = PRESTART_CLOCK_BOX
    clock_points = [(x, y) for x, y in changed if (x, y) not in admitted]
    if any(not (clock_left <= x < clock_right and clock_top <= y < clock_bottom)
           for x, y in clock_points):
        raise JourneyError("preStart pixels changed outside exact cursor components")
    clock_bbox = (None if not clock_points else
                  [min(x for x, _y in clock_points), min(y for _x, y in clock_points),
                   max(x for x, _y in clock_points) + 1,
                   max(y for _x, y in clock_points) + 1])
    masked_digests = [prestart_masked_frame_sha256(frame) for frame in (before, after)]
    if masked_digests != [PRESTART_MASKED_FRAME_SHA256] * 2:
        raise JourneyError("preStart semantic pixels differ outside calibrated masks")
    mask_area = sum((right - left) * (bottom - top)
                    for _name, (left, top, right, bottom), _count, _digest
                    in PRESTART_CURSOR_COMPONENTS)
    return {"verdict": "VERIFIED_CURSOR_RELOCATION",
            "reference": {"path": str(reference), "sha256": sha256(reference)},
            "prepress": {"path": str(prepress), "sha256": sha256(prepress)},
            "frameSize": [640, 480], "changedPixels": len(changed),
            "differenceSha256": difference_sha256,
            "components": components, "byteEqualityOutsideMasks": True,
            "clockExclusion": {"box": list(PRESTART_CLOCK_BOX),
                "areaPixels": ((clock_right - clock_left) * (clock_bottom - clock_top)),
                "changedPixels": len(clock_points), "changedBoundingBox": clock_bbox,
                "limitedToMenuClock": True},
            "maskedFrameSha256": PRESTART_MASKED_FRAME_SHA256,
            "maskedReferenceSha256": masked_digests[0],
            "maskedPrepressSha256": masked_digests[1],
            "maskAreaPixels": mask_area, "startControlAreaPixels": 90 * 20,
            "limitedExclusion": ("only pixels inside the independently calibrated menu-clock "
                                 "box are ignored; no installer pixels are ignored"),
            "boundedUnknown": ("pixels under the new cursor are unobservable in prepress; "
                               "Start semantics are independently bound by UIDUMP")}


def copy_progress_signature(snapshot) -> tuple[object, ...] | None:
    """Recognize only a visible nonmodal 9.2.1 copy/progress parent."""
    front = snapshot.front_window()
    if (snapshot.modal_active or front is None or front.is_dialog or
            front.title != "Install Mac OS 9.2.1" or not front.active or
            not front.visible or not has_installer_menu(snapshot)):
        return None
    visible = [item for item in front.items if not item.hidden and
               item.rect.top < 480 and item.rect.bottom > 0]
    texts = [item.text.strip() for item in visible if item.text.strip()]
    folded = "\n".join(texts).casefold()
    grammar = tuple(token for token in
                    ("installing", "copying", "items remaining", "time remaining",
                     "preparing", "processing") if token in folded)
    buttons = [(item.text, item.actionable, item.live_state)
               for item in visible if item.type == "button"]
    if (not grammar or any(item.text == "Start" for item in visible) or
            any(item.actionable is True and item.text not in ("Stop", "Cancel")
                for item in visible if item.type == "button") or
            buttons not in ([], [("Stop", True, "live")], [("Cancel", True, "live")])):
        return None
    return (front.title, tuple(texts), tuple(buttons), grammar,
            tuple((item.type, item.text, item.enabled, item.actionable,
                   item.live_state, item.hidden,
                   item.rect.left, item.rect.top, item.rect.right, item.rect.bottom)
                  for item in front.items))


ONE_START_RECEIPT_SHA256 = \
    "fa951c7f8edeba6db5a1bc9fc0230b38dea49f00f622938b1bbcd0f81868f69f"
ONE_START_CONTROL_BUNDLE_SHA256 = \
    "52c0aeeb4ba4a74acb9327e2e9bac6a495c1c15d750ada219e7ffe9f223c48c7"
ONE_START_BANKED_EVIDENCE = {
    "prepress-ui": "edf03d206bb1e0f80cf5753285285eab2ed38632cfdf7b13382d2e91671558b7",
    "prepress-png": "cb2866de991c9daf77efcefa54b79e7eb6b0dbc4420b9b9ff3bf0597b1553200",
    "held-start-png": "563de7475b78e6770ac4569a8b907251c96636c111ea70ee1d3f3236dcb8d3eb",
    "observed-1-rawUidump": "bc839a0767f6383f2d4b622f0b928dde04c309b966d16bade47ce31ca0fd26eb",
    "observed-1-text": "e3c0aa27e7c5788a5cf8705fc0188569c8ae59cbf4f5e912fab3f65dae6aa827",
    "observed-1-png": "70b8b9554c6352604abd4654b9ef8fb25447734f2a316ea1858c6b5ca881c8c7",
    "run-boot.log": "0088ab1218735a324968eafcfca69d326cf9c70c928e5e41cb2bdffca721a3ec",
    "run-host-exclusive.json":
        "a5cf694531858dc92cf42c7451e3426264c362062719722e17523d4ec94e510d",
}
ONE_START_CONTROL_OWNED = {
    "receipt.json": ONE_START_RECEIPT_SHA256,
    "calibration-receipt.json": PRESTART_CALIBRATION_SHA256,
    "calibration-dependency-candidate-receipt.json": PRESTART_SOURCE_SHA256,
    "calibration-dependency-candidate-frame-1.json":
        "7d40ae39a133c863e7ece8ef8b199a05f16c27be05eb898194a6454e48ebdd49",
    "calibration-dependency-candidate-frame-1.png":
        "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
    "calibration-dependency-candidate-frame-2.json":
        "1e209bdd70835c96306464011ec415af0599a8d939ab37c3f117b42702463c3b",
    "calibration-dependency-candidate-frame-2.png":
        "ba2ac379ec20af273292dc3becb600845b1578d4b7d6df2bc704241d081a6deb",
    "calibration-dependency-candidate-baseline.log":
        PRESTART_DISAGREE_HASHES["baseline.log"],
    **{f"calibration-dependency-disagree-{name}": digest
       for name, digest in PRESTART_DISAGREE_HASHES.items()},
    **{f"calibration-dependency-run-{name}": digest
       for name, (_path, digest) in PRESTART_RUN_ARTIFACTS.items()},
    **ONE_START_BANKED_EVIDENCE,
}


def post_start_state(snapshot, app_event: dict[str, object] | None) -> str:
    """Name the measured post-Start frontier without treating no front window as modal."""
    windows = getattr(snapshot, "windows", ())
    hidden = {window.title: window for window in windows
              if window.title in ("Install Mac OS 9.2.1", "Help")}
    installer_hidden = (set(hidden) == {"Install Mac OS 9.2.1", "Help"} and all(
        not window.visible and not window.active and
        [window.content_bounds.left, window.content_bounds.top,
         window.content_bounds.right, window.content_bounds.bottom] == [0, 0, 0, 0] and
        [window.struct_bounds.left, window.struct_bounds.top,
         window.struct_bounds.right, window.struct_bounds.bottom] == [0, 0, 0, 0] and
        all(item.actionable is not True for item in window.items)
        for window in hidden.values()))
    if (not snapshot.modal_active and snapshot.raw.get("frontWindowIndex") == -1 and
            app_event is not None and app_event.get("frontApp") == "Finder" and
            app_event.get("modal") == 0 and installer_hidden):
        return "FINDER_FRONT_WITH_INSTALLER_HIDDEN_AFTER_START"
    front = snapshot.front_window()
    if snapshot.modal_active:
        return "MODAL_AFTER_START"
    if front is None:
        return "NO_STRUCTURED_FRONT_WINDOW_AFTER_START"
    if front.is_dialog:
        return "DIALOG_AFTER_START"
    if (_n().copy_progress_signature(snapshot) and app_event is not None and
            app_event.get("frontApp") == "Mac OS Install" and
            app_event.get("modal") == 0):
        return "INSTALLER_PROGRESS"
    return "AMBIGUOUS_AFTER_START"


def post_start_app_event(boot_log: Path, snapshot, *,
                         after_ticks: int = -1) -> dict[str, object] | None:
    """Select the bounded APP event for either Finder-hidden or installer-front state."""
    if snapshot.front_window() is not None:
        expected_modal = 1 if snapshot.front_window().is_dialog else 0
        event = _n().recent_modal_app_event(boot_log, snapshot,
            expected_app="Mac OS Install", expected_modal=expected_modal,
            max_age_ticks=300)
        return event if event is not None and event["ticks"] > after_ticks else None
    ticks = snapshot.raw.get("ticks")
    if not isinstance(ticks, int) or isinstance(ticks, bool):
        return None
    pattern = re.compile(
        r"^\[APP\] frontApp='([^']*)' modal=(\d+) win=(0x[0-9a-fA-F]+) "
        r"title='([^']*)' ticks=(\d+)$")
    events = []
    for line in boot_log.read_text(errors="replace").splitlines():
        match = pattern.match(line)
        if match and after_ticks < int(match.group(5)) <= ticks:
            events.append({"frontApp": match.group(1), "modal": int(match.group(2)),
                           "window": match.group(3).lower(), "title": match.group(4),
                           "ticks": int(match.group(5)), "line": line})
    if not events:
        return None
    event = events[-1]
    age = ticks - event["ticks"]
    if not (event["frontApp"] == "Finder" and event["modal"] == 0 and
            event["title"] == "Mac OS 9.2.1" and age <= 300):
        return None
    return {**event, "snapshotTicks": ticks, "ageTicks": age, "maxAgeTicks": 300}


COPY_SHEET_STATIC_CROPS = {
    "installSoftware": ((65, 108, 573, 158),
        "860be002fc642942ed7762f5b916784212d578555791afc9ca9c49e9011c9386"),
    "targetStatement": ((65, 158, 573, 207),
        "2a78920c627776c15be3291c7d64c41f365bc476a744d304d15eaeb02615ec01"),
    "status": ((133, 220, 423, 240),
        "9f181bdf8e184621420168f56694575fe222cb804581100d4652d3761299aa39"),
    "eta": ((133, 266, 423, 282),
        "6ccef101cef28d16d4f51061a5d5897ef0c3b36784b0a837c37fd3d65411ffa4"),
}
COPY_SHEET_BAR_BOX = (133, 249, 423, 261)
COPY_SHEET_SOURCE_SHA256 = \
    "d3a7a4243002c8013e6841b4a226f349787daeb974e4a87109adfd5a300a5514"
COPY_SHEET_SOURCE_EVIDENCE = {
    "sheet-raw.json": "f7f96ebe8a8902134c5c3b668e02e007c633f89cff8c31ca35f44db23d1cdcd3",
    "sheet-text.txt": "288b0fb0c424637f1a6b47ed409d4aad040f494ebb69511c39fe757c81f4981f",
    "sheet.png": "1e0e305ba43bf7776d78652a9f22eebd2b56433eecabd5bb6d009d7f5f45bcf3",
    "boot.log": "60ccede3548feb773379bee951e3e032675e5d1a938404a0381febc9f5ad500c",
    "host-exclusive.json":
        "425ad73404d4714a1f0b913a627164fbfd25a4d8c97bb1d991e4175e0dad055a",
}
COPY_SHEET_SECOND_SOURCE = Path(
    "/private/tmp/ns1151-native921-start-observer.f8d52409f/artifacts/"
    "inspect-installer-one-start-observer.json")
COPY_SHEET_SECOND_SHA256 = \
    "890e0e5cd116cc316631a03381a52a83fe276ec22f418d34465b087424e3ea58"
COPY_SHEET_SECOND_EVIDENCE = {
    "sheet-raw.json": "46fbce2765ae94206f34a2891369dc963fb60783883e50920ee6ccc34b4ad09d",
    "sheet-text.txt": "288b0fb0c424637f1a6b47ed409d4aad040f494ebb69511c39fe757c81f4981f",
    "sheet.png": "c144c24068c6db025022fc555bbdabd17fcb78a91874b99ee877c18b41159d65",
    "boot.log": "217065c409997ddb79644173dd8585c7b69e2d0148ec70babf11040334c4a04d",
    "host-exclusive.json":
        "354c94fd73e43b0d4de96fad9b6e648e94403f15f7de6ba9f7c36352af9d4cf8",
}

STAGE_TRANSITION_SOURCE_SHA256 = \
    "7e54b3220d79443d395d6e6d09d20e5b16e45a3a4f22073d4c186105ae588a65"
STAGE_TRANSITION_BUNDLE_SHA256 = \
    "0446653c658b91f9f0a9361c08d5c2092786b776581edee8247508e9e360c8c0"
STAGE_TRANSITION_NAMES_SHA256 = \
    "490a012a1b05a883034fbcaf66b5b81a8f57f91748a24054336d5c337411dc50"
INSTALLING_STATUS_SHA256 = \
    "afacb974ec27e15c3e3630221fdf0edbee7ebd94fc2039629951449836dc5f8a"
INSTALLING_ETA_SHA256 = \
    "b10f18d8ee8c0b4901a445bc87fe0c6c963206db74a94ee7620b2c9c44f58180"


def installing_stage_landmark(snapshot, png: Path,
                              app_event: dict[str, object] | None) -> dict[str, object] | None:
    """Recognize the separately calibrated Installing epoch, never an A/B/A continuation."""
    base = copy_sheet_landmark_structure(snapshot, app_event)
    if base is None:
        return None
    progress = base["progress"]
    if progress.live.value <= 0:
        return None
    try:
        with Image.open(png) as handle:
            frame = handle.convert("RGB")
    except OSError:
        return None
    if frame.size != (640, 480):
        return None
    status = hashlib.sha256(frame.crop(COPY_SHEET_STATIC_CROPS["status"][0]).tobytes()).hexdigest()
    eta = hashlib.sha256(frame.crop(COPY_SHEET_STATIC_CROPS["eta"][0]).tobytes()).hexdigest()
    header = {name: hashlib.sha256(frame.crop(box).tobytes()).hexdigest()
              for name, (box, _digest) in COPY_SHEET_STATIC_CROPS.items()
              if name in ("installSoftware", "targetStatement")}
    if (status != INSTALLING_STATUS_SHA256 or eta != INSTALLING_ETA_SHA256 or
            any(header[name] != COPY_SHEET_STATIC_CROPS[name][1] for name in header)):
        return None
    return {"kind": "INSTALLING_MAC_OS_9_2_1", "stageOrdinal": 2,
            "statusSha256": status, "etaSha256": eta,
            "barSha256": hashlib.sha256(
                frame.crop(COPY_SHEET_BAR_BOX).tobytes()).hexdigest(),
            "controlRange": {"min": progress.live.min, "value": progress.live.value,
                             "max": progress.live.max},
            "dialogPtr": _n().vm_gate.window_ptr(snapshot, snapshot.front_window()),
            "parentPtr": _n().vm_gate.window_ptr(snapshot, snapshot.windows[1])}


def installer_worker_front_sheet_unobservable(snapshot) -> dict[str, object] | None:
    """Recognize the calibrated B epoch where Backend A cannot expose sheet items."""
    front = snapshot.front_window()
    if (front is None or front.title != "" or front.is_dialog or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [60, 86, 579, 413] or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [0, 0, 0, 0] or
            front.items or (snapshot.menu_bar is not None and snapshot.menu_bar.menus)):
        return None
    return {"kind": "INSTALLER_WORKER_FRONT_SHEET_UNOBSERVABLE",
            "ptr": _n().vm_gate.window_ptr(snapshot, front), "active": front.active}


def copy_sheet_landmark_structure(snapshot, app_event: dict[str, object] | None) -> \
        dict[str, object] | None:
    """Return the common guest-owned progress structure without interpreting its pixels."""
    front = snapshot.front_window()
    if (front is None or not front.is_dialog or not front.active or not front.visible or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [124, 214, 514, 284] or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [118, 208, 521, 291] or
            app_event is None or app_event.get("frontApp") != "Mac OS Install" or
            app_event.get("modal") != 1 or len(snapshot.windows) != 3):
        return None
    parent, help_window = snapshot.windows[1], snapshot.windows[2]
    cancel = [item for item in front.items if item.type == "button"]
    controls = [item for item in front.items if item.type == "control"]
    starts = [item for item in parent.items if item.type == "button" and item.text == "Start"]
    actionable = [item.text for window in snapshot.windows for item in window.items
                  if item.actionable is True]
    if (parent.title != "Install Mac OS 9.2.1" or not parent.visible or parent.active or
            len(cancel) != 1 or cancel[0].text != "Cancel" or cancel[0].actionable is not True or
            actionable != ["Cancel"] or len(controls) != 1 or controls[0].live is None or
            controls[0].live.source != "ControlRecord" or not controls[0].live.visible or
            not isinstance(controls[0].live.min, int) or isinstance(controls[0].live.min, bool) or
            controls[0].live.min != 0 or not isinstance(controls[0].live.max, int) or
            isinstance(controls[0].live.max, bool) or not 0 < controls[0].live.max <= 32767 or
            not isinstance(controls[0].live.value, int) or isinstance(controls[0].live.value, bool) or
            not controls[0].live.min <= controls[0].live.value <= controls[0].live.max or
            len(starts) != 1 or starts[0].enabled or starts[0].actionable is not False or
            help_window.title != "Help" or help_window.visible or help_window.active):
        return None
    return {"progress": controls[0]}


def advance_installing_epoch(rows: list[dict[str, object]], *, nonce: str, ticks: int,
                             now: float, landmark: dict[str, object],
                             sample: dict[str, object]) -> bool:
    """Require continuous C rows; any B caller must clear rows before re-entry."""
    if not rows:
        rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                     "landmark": landmark, "sample": sample})
        return False
    first, prior = rows[0], rows[-1]
    if (landmark["controlRange"]["min"] != prior["landmark"]["controlRange"]["min"] or
            landmark["controlRange"]["max"] != prior["landmark"]["controlRange"]["max"] or
            landmark["dialogPtr"] != prior["landmark"]["dialogPtr"] or
            landmark["parentPtr"] != prior["landmark"]["parentPtr"]):
        rows[:] = [{"nonce": nonce, "ticks": ticks, "monotonic": now,
                    "landmark": landmark, "sample": sample}]
        return False
    # No later stage has been independently calibrated.  Within C, both the
    # guest ControlRecord and rendered bar must advance relative to the
    # immediately preceding authenticated C sample.
    forward = (landmark["controlRange"]["value"] >
               prior["landmark"]["controlRange"]["value"] and
               landmark["barSha256"] != prior["landmark"]["barSha256"])
    if (nonce == prior["nonce"] or ticks <= prior["ticks"] or
            now - first["monotonic"] < 10.0 or not forward):
        return False
    rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                 "landmark": landmark, "sample": sample})
    return True


def bank_observed_copy_checkpoint(artifacts: Path,
                                  rows: list[dict[str, object]]) -> dict[str, object]:
    """Write one immutable progress fact, detached from the live row accumulator."""
    checkpoint_path = artifacts / "observed-copy-progress-checkpoint.json"
    checkpoint = {"verdict": "VERIFIED_OBSERVED_COPY_PROGRESS",
                  "rows": json.loads(json.dumps(rows)), "actionsAfterStart": 0,
                  "installCompletion": "UNMEASURED"}
    with checkpoint_path.open("x") as handle:
        json.dump(checkpoint, handle, indent=2)
        handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"receipt": checkpoint, "path": str(checkpoint_path),
            "sha256": sha256(checkpoint_path)}


def freeze_observed_progress_once(artifacts: Path,
                                  banked: dict[str, object] | None,
                                  rows: list[dict[str, object]]) -> dict[str, object]:
    """Return an existing bank unchanged; only the first qualifying pair may create it."""
    return banked if banked is not None else bank_observed_copy_checkpoint(artifacts, rows)


def forward_watchdog_mark(previous: float, now: float, *, authenticated: bool) -> float:
    """Only a measured forward-work event may move the watchdog clock."""
    return now if authenticated else previous


def validate_stage_transition_semantics(source_receipt: dict[str, object],
                                        evidence: dict[str, Path]) -> dict[str, object]:
    """Reproduce A/B/C and bind the blank B rows to the recorded worker chronology."""
    samples = source_receipt.get("observed", [])
    if len(samples) != 8:
        raise JourneyError("stage-transition chronology does not contain eight samples")
    snapshots = [_n().uidump.Snapshot(json.loads(
        evidence[f"observed-{ordinal}-rawUidump"].read_text()))
        for ordinal in range(1, 9)]
    a = copy_sheet_landmark(snapshots[3], evidence["observed-4-png"],
                            samples[3].get("appEvent"))
    c = installing_stage_landmark(snapshots[7], evidence["observed-8-png"],
                                  samples[7].get("appEvent"))
    if (a is None or c is None or
            a["controlRange"] != {"min": 0, "value": 0, "max": 395} or
            c["controlRange"] != {"min": 0, "value": 20, "max": 395}):
        raise JourneyError("stage-transition A/C controls do not reproduce")
    a_front, c_front = snapshots[3].front_window(), snapshots[7].front_window()
    a_control = [item for item in a_front.items if item.type == "control"]
    c_control = [item for item in c_front.items if item.type == "control"]
    cross_link = {
        "dialogPtr": _n().vm_gate.window_ptr(snapshots[3], a_front),
        "parentPtr": _n().vm_gate.window_ptr(snapshots[3], snapshots[3].windows[1]),
        "controlIndex": a_control[0].index if len(a_control) == 1 else None}
    if (len(c_control) != 1 or cross_link != {
            "dialogPtr": _n().vm_gate.window_ptr(snapshots[7], c_front),
            "parentPtr": _n().vm_gate.window_ptr(snapshots[7], snapshots[7].windows[1]),
            "controlIndex": c_control[0].index}):
        raise JourneyError("stage-transition A/C guest-owned identities differ")
    boot_text = evidence["run-boot.log"].read_text(errors="replace")
    app_rows = [(match.group(1), int(match.group(2))) for match in re.finditer(
        r"^\[APP\] frontApp='([^']+)' .* ticks=(\d+)$", boot_text, re.MULTILINE)]
    b_rows = []
    for ordinal in range(5, 8):
        snapshot, sample = snapshots[ordinal - 1], samples[ordinal - 1]
        worker = installer_worker_front_sheet_unobservable(snapshot)
        ticks = sample.get("ticks")
        nearby = {app for app, app_ticks in app_rows
                  if isinstance(ticks, int) and abs(app_ticks - ticks) <= 20}
        if (worker is None or sample.get("appEvent") is not None or
                "Mac OS Install" not in nearby or
                not nearby.intersection({"CleanupApp", "Installer Engine"})):
            raise JourneyError("stage-transition B lacks installer worker APP chronology")
        b_rows.append({"ordinal": ordinal, **worker, "nearbyApps": sorted(nearby)})
    return {"updating": a, "installingCandidate": c,
            "guestOwnedCrossLink": cross_link,
            "installerWorkerFrontSheetUnobservable": b_rows}


def produce_copy_sheet_calibration(source: Path, caller_sha256: str,
                                   destination: Path) -> dict[str, object]:
    identity, data = immutable_file_snapshot(source)
    if caller_sha256 != COPY_SHEET_SOURCE_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("copy-sheet source receipt differs from banked SHA-256")
    receipt = json.loads(data)
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                       "startOrInstall": 1, "retries": 0} and
            receipt.get("installCompletion") == "UNMEASURED"):
        raise JourneyError("copy-sheet source receipt semantic contract differs")
    sample = receipt["unexpected"]["sample"]
    root = Path(sample["rawUidump"]).parent
    second_identity, second_data = immutable_file_snapshot(_n().COPY_SHEET_SECOND_SOURCE)
    if second_identity["sha256"] != _n().COPY_SHEET_SECOND_SHA256:
        raise JourneyError("second organic copy-sheet receipt differs")
    second_receipt = json.loads(second_data)
    if not (second_receipt.get("verdict") == "INCONCLUSIVE" and
            second_receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            second_receipt.get("actions") == {"agree": 1, "disagree": 0,
                                              "startOrInstall": 1, "retries": 0} and
            second_receipt.get("installCompletion") == "UNMEASURED"):
        raise JourneyError("second organic copy-sheet semantic contract differs")
    second_sample = second_receipt["unexpected"]["sample"]
    second_root = Path(second_sample["rawUidump"]).parent
    specs = (
        ("control-395-source-receipt.json", source, caller_sha256),
        ("sheet-raw.json", Path(sample["rawUidump"]), COPY_SHEET_SOURCE_EVIDENCE["sheet-raw.json"]),
        ("sheet-text.txt", Path(sample["text"]), COPY_SHEET_SOURCE_EVIDENCE["sheet-text.txt"]),
        ("sheet.png", Path(sample["png"]), COPY_SHEET_SOURCE_EVIDENCE["sheet.png"]),
        ("boot.log", Path("/tmp/ss-slots/slot0/runs/20260830-075640.17507/boot.log"),
         COPY_SHEET_SOURCE_EVIDENCE["boot.log"]),
        ("host-exclusive.json", root / "host-exclusive.json",
         COPY_SHEET_SOURCE_EVIDENCE["host-exclusive.json"]),
        ("control-392-source-receipt.json", _n().COPY_SHEET_SECOND_SOURCE,
         _n().COPY_SHEET_SECOND_SHA256),
        ("control-392-sheet-raw.json", Path(second_sample["rawUidump"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet-raw.json"]),
        ("control-392-sheet-text.txt", Path(second_sample["text"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet-text.txt"]),
        ("control-392-sheet.png", Path(second_sample["png"]),
         COPY_SHEET_SECOND_EVIDENCE["sheet.png"]),
        ("control-392-boot.log", Path("/tmp/ss-slots/slot0/runs/20260830-081421.34372/boot.log"),
         COPY_SHEET_SECOND_EVIDENCE["boot.log"]),
        ("control-392-host-exclusive.json", second_root / "host-exclusive.json",
         COPY_SHEET_SECOND_EVIDENCE["host-exclusive.json"]),
    )
    snapshots = []
    for name, path, digest in specs:
        before, payload = immutable_file_snapshot(path)
        if before["sha256"] != digest:
            raise JourneyError(f"copy-sheet source evidence differs: {name}")
        snapshots.append({"name": name, "source": path, "identity": before, "bytes": payload})
    raw_snapshot = _n().uidump.Snapshot(json.loads(snapshots[1]["bytes"]))
    event = post_start_app_event(snapshots[4]["source"], raw_snapshot, after_ticks=1839)
    landmark = copy_sheet_landmark(raw_snapshot, snapshots[3]["source"], event)
    if landmark is None:
        raise JourneyError("copy-sheet source does not reproduce exact landmark")
    second_snapshot = _n().uidump.Snapshot(json.loads(snapshots[7]["bytes"]))
    second_event = post_start_app_event(snapshots[10]["source"], second_snapshot,
                                        after_ticks=1901)
    second_landmark = copy_sheet_landmark(
        second_snapshot, snapshots[9]["source"], second_event)
    if second_landmark is None:
        raise JourneyError("second organic copy-sheet control does not reproduce landmark")
    with Image.open(snapshots[3]["source"]) as handle:
        first_pixels = handle.convert("RGB")
    with Image.open(snapshots[9]["source"]) as handle:
        second_pixels = handle.convert("RGB")
    if first_pixels.crop((0, 20, 640, 480)).tobytes() != \
            second_pixels.crop((0, 20, 640, 480)).tobytes():
        raise JourneyError("organic copy-sheet controls differ outside menu-bar clock")
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("copy-sheet source changed during custody")
    result = {"verdict": "INCONCLUSIVE", "sourceVerdict": "INCONCLUSIVE",
              "copySheetCalibration": {"verdict": "VERIFIED_COPY_SHEET_CALIBRATION",
                                       "controls": [landmark, second_landmark],
                                       "nonClockPixelsEqual": True,
                                       "comparisonBox": [0, 20, 640, 480], "actions": 0},
              "sourceReceiptSha256": caller_sha256,
              "variationReceiptSha256": _n().COPY_SHEET_SECOND_SHA256,
              "ownedArtifacts": owned,
              "actions": {"startOrInstall": 0},
              "noForge": "offline custody/calibration only; no guest input or result write"}
    out = destination / "copy-sheet-calibration.json"
    with out.open("x") as handle:
        json.dump(result, handle, indent=2); handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result["receiptPath"], result["receiptSha256"] = str(out.resolve()), sha256(out)
    if not recheck_copy_sheet_calibration(out, result["receiptSha256"]):
        raise JourneyError("copy-sheet calibration failed immediate recheck")
    return result


def produce_stage_transition_calibration(source: Path, caller_sha256: str,
                                         destination: Path) -> dict[str, object]:
    """Own the A/B/C chronology without promoting it to completed copy or install."""
    root_identity, root_bytes = immutable_file_snapshot(source)
    if caller_sha256 != _n().STAGE_TRANSITION_SOURCE_SHA256 or \
            root_identity["sha256"] != caller_sha256:
        raise JourneyError("stage-transition source differs from banked receipt")
    receipt = json.loads(root_bytes)
    if not (receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("scope") == "installer-one-start-copy-discovery" and
            receipt.get("actions") == {"agree": 1, "disagree": 0,
                                       "startOrInstall": 1, "retries": 0} and
            receipt.get("installCompletion") == "UNMEASURED" and
            receipt.get("observationOutcome") == "DIALOG_AFTER_START" and
            len(receipt.get("observed", [])) == 8):
        raise JourneyError("stage-transition source semantic contract differs")
    specs = [("source-receipt.json", source, caller_sha256)]
    for sample in receipt["observed"]:
        ordinal = sample["ordinal"]
        for key, digest_key in (("rawUidump", "rawSha256"), ("png", "pngSha256"),
                                ("text", None)):
            path = Path(sample[key])
            digest = sample[digest_key] if digest_key else sha256(path)
            specs.append((f"observed-{ordinal}-{key}", path, digest))
    run_root = Path("/tmp/ss-slots/slot0/runs/20260830-091054.62842")
    specs.extend((("run-boot.log", run_root / "boot.log",
                   "e14f2cbeb71b915a9b0c9a8b657b3de1a6ca5f585bf4e30e35e1b3b90880fb26"),
                  ("run-host-exclusive.json", Path(receipt["observed"][0]["rawUidump"]).parent /
                   "host-exclusive.json",
                   "0ad2c9809c3389f6ecad105b081db714ac09231ffff29784fd0703bc715a0a43")))
    for admission_name in ("preStartCalibrationAdmission", "oneStartControlAdmission",
                           "copySheetCalibrationAdmission"):
        admission = receipt.get(admission_name) or {}
        if admission.get("postCleanupValidation") != "VERIFIED":
            raise JourneyError(f"stage-transition {admission_name} was not revalidated")
        for row in admission.get("ownedArtifacts", []):
            specs.append((f"admission-{admission_name}-{row['name']}", Path(row["path"]),
                          row["identity"]["sha256"]))
    if len({name for name, _path, _digest in specs}) != len(specs):
        raise JourneyError("stage-transition dependency names are not unique")
    snapshots = []
    for name, path, expected in specs:
        identity, payload = immutable_file_snapshot(path)
        if identity["sha256"] != expected:
            raise JourneyError(f"stage-transition evidence differs: {name}")
        snapshots.append({"name": name, "source": path,
                          "identity": identity, "bytes": payload})
    semantics = validate_stage_transition_semantics(
        receipt, {row["name"]: row["source"] for row in snapshots})
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    fd = os.open(destination, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("stage-transition source changed during custody")
    result = {"verdict": "INCONCLUSIVE", "scope": "installer-stage-transition-calibration",
              "sourceReceiptSha256": caller_sha256,
              "stageCalibration": {"verdict": "VERIFIED_STAGE_TRANSITION_CALIBRATION",
                  **semantics,
                  "actions": 0, "cannotPromoteAlone": True},
              "actions": {"agree": 0, "disagree": 0, "startOrInstall": 0, "retries": 0},
              "sourceArtifactsSelfContained": True, "ownedArtifacts": owned,
              "noForge": "offline A/B/C custody only; no guest input or completion claim"}
    out = destination / "stage-transition-calibration.json"
    with out.open("x") as handle:
        json.dump(result, handle, indent=2); handle.write("\n"); handle.flush(); os.fsync(handle.fileno())
    fd = os.open(destination, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    result["receiptPath"], result["receiptSha256"] = str(out.resolve()), sha256(out)
    if not recheck_stage_transition_calibration(out, result["receiptSha256"], banked=False):
        raise JourneyError("stage-transition calibration failed immediate recheck")
    return result


def recheck_stage_transition_calibration(path: Path, caller_sha256: str, *,
                                         banked: bool = True) -> bool:
    try:
        identity, data = immutable_file_snapshot(path); receipt = json.loads(data)
        rows = receipt.get("ownedArtifacts", [])
        names = [row["name"] for row in rows]
        name_digest = hashlib.sha256(
            ("\n".join(sorted(names)) + "\n").encode()).hexdigest()
        evidence = {row["name"]: Path(row["path"]) for row in rows}
        source_receipt = json.loads(evidence["source-receipt.json"].read_text())
        semantics = validate_stage_transition_semantics(source_receipt, evidence)
        calibration = receipt.get("stageCalibration", {})
        return bool(identity["sha256"] == caller_sha256 and
            (not banked or caller_sha256 == STAGE_TRANSITION_BUNDLE_SHA256) and
            receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("sourceReceiptSha256") == _n().STAGE_TRANSITION_SOURCE_SHA256 and
            receipt.get("stageCalibration", {}).get("verdict") ==
                "VERIFIED_STAGE_TRANSITION_CALIBRATION" and
            calibration.get("actions") == 0 and
            calibration.get("cannotPromoteAlone") is True and
            all(calibration.get(key) == value for key, value in semantics.items()) and
            receipt.get("actions") == {"agree": 0, "disagree": 0,
                                        "startOrInstall": 0, "retries": 0} and
            len(rows) == 88 and len(set(names)) == 88 and
            name_digest == STAGE_TRANSITION_NAMES_SHA256 and
            all(immutable_file_identity(Path(row["path"])) == row["identity"] for row in rows))
    except (OSError, KeyError, IndexError, AttributeError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_stage_transition_calibration(path: Path,
                                          caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or \
            not recheck_stage_transition_calibration(path, caller_sha256):
        raise JourneyError("stage-transition calibration is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("stage-transition dependency changed")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_stage_transition_calibration(bundle: dict[str, object],
                                     artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"stage-transition-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"]); handle.flush(); os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    fd = os.open(artifacts, os.O_RDONLY)
    try: os.fsync(fd)
    finally: os.close(fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_stage_transition(provenance: dict[str, object] | None) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and
                    provenance.get("callerSha256") == STAGE_TRANSITION_BUNDLE_SHA256 and
                    len(rows) == 89 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


def recheck_copy_sheet_calibration(path: Path, caller_sha256: str) -> bool:
    try:
        identity, data = immutable_file_snapshot(path)
        receipt = json.loads(data)
        expected = {"control-395-source-receipt.json": COPY_SHEET_SOURCE_SHA256,
                    **COPY_SHEET_SOURCE_EVIDENCE,
                    "control-392-source-receipt.json": _n().COPY_SHEET_SECOND_SHA256,
                    **{f"control-392-{name}": digest
                       for name, digest in COPY_SHEET_SECOND_EVIDENCE.items()}}
        return bool(identity["sha256"] == caller_sha256 and
            receipt.get("verdict") == "INCONCLUSIVE" and
            receipt.get("copySheetCalibration", {}).get("verdict") ==
                "VERIFIED_COPY_SHEET_CALIBRATION" and
            receipt.get("copySheetCalibration", {}).get("actions") == 0 and
            receipt.get("copySheetCalibration", {}).get("nonClockPixelsEqual") is True and
            receipt.get("sourceReceiptSha256") == COPY_SHEET_SOURCE_SHA256 and
            receipt.get("variationReceiptSha256") == _n().COPY_SHEET_SECOND_SHA256 and
            receipt.get("copySheetCalibration", {}).get("comparisonBox") ==
                [0, 20, 640, 480] and
            len(receipt.get("copySheetCalibration", {}).get("controls", [])) == 2 and
            [row.get("controlRange") for row in
             receipt.get("copySheetCalibration", {}).get("controls", [])] == [
                {"min": 0, "value": 0, "max": 395},
                {"min": 0, "value": 0, "max": 392}] and
            receipt.get("actions", {}).get("startOrInstall") == 0 and
            {row["name"]: row["identity"]["sha256"]
             for row in receipt["ownedArtifacts"]} == expected and
            all(immutable_file_identity(Path(row["path"])) == row["identity"]
                for row in receipt["ownedArtifacts"]))
    except (OSError, KeyError, TypeError, ValueError, json.JSONDecodeError, JourneyError):
        return False


def validate_copy_sheet_calibration(path: Path, caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or not recheck_copy_sheet_calibration(
            path, caller_sha256):
        raise JourneyError("copy-sheet calibration bundle is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("copy-sheet calibration dependency changed")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_copy_sheet_calibration(bundle: dict[str, object], artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"copy-sheet-calibration-{row['name']}"
        with destination.open("xb") as handle:
            handle.write(row["bytes"]); handle.flush(); os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_copy_sheet(provenance: dict[str, object]) -> bool:
    try:
        rows = provenance["ownedArtifacts"]
        return bool(provenance.get("verdict") == "VERIFIED_CONTROL" and len(rows) == 13 and
                    all(immutable_file_identity(Path(row["path"])) == row["identity"]
                        for row in rows))
    except (OSError, KeyError, TypeError, JourneyError):
        return False


def admitted_copy_sheet_landmark(snapshot, png: Path,
                                 app_event: dict[str, object] | None,
                                 provenance: dict[str, object] | None) -> \
        dict[str, object] | None:
    """Expose the measured sheet to a live run only through owned calibration."""
    if provenance is None or not recheck_owned_copy_sheet(provenance):
        return None
    return copy_sheet_landmark(snapshot, png, app_event)


def copy_sheet_landmark(snapshot, png: Path,
                        app_event: dict[str, object] | None) -> dict[str, object] | None:
    """Bind the measured 9.2.1 driver-update sheet that Backend A renders textless."""
    front = snapshot.front_window()
    if (front is None or not front.is_dialog or not front.active or not front.visible or
            [front.content_bounds.left, front.content_bounds.top,
             front.content_bounds.right, front.content_bounds.bottom] != [124, 214, 514, 284] or
            [front.struct_bounds.left, front.struct_bounds.top,
             front.struct_bounds.right, front.struct_bounds.bottom] != [118, 208, 521, 291] or
            app_event is None or app_event.get("frontApp") != "Mac OS Install" or
            app_event.get("modal") != 1 or len(snapshot.windows) != 3):
        return None
    parent = snapshot.windows[1]
    help_window = snapshot.windows[2]
    cancel = [item for item in front.items if item.type == "button"]
    progress = [item for item in front.items if item.type == "control"]
    parent_start = [item for item in parent.items
                    if item.type == "button" and item.text == "Start"]
    actionable = [item.text for window in snapshot.windows for item in window.items
                  if item.actionable is True]
    if (parent.title != "Install Mac OS 9.2.1" or not parent.visible or parent.active or
            [parent.content_bounds.left, parent.content_bounds.top,
             parent.content_bounds.right, parent.content_bounds.bottom] != [66, 108, 572, 406] or
            len(cancel) != 1 or cancel[0].text != "Cancel" or
            cancel[0].actionable is not True or
            [cancel[0].rect.left, cancel[0].rect.top,
             cancel[0].rect.right, cancel[0].rect.bottom] != [436, 242, 506, 264] or
            actionable != ["Cancel"] or len(progress) != 1 or
            [progress[0].rect.left, progress[0].rect.top,
             progress[0].rect.right, progress[0].rect.bottom] != [133, 249, 423, 261] or
            progress[0].live is None or progress[0].live.source != "ControlRecord" or
            not progress[0].live.visible or
            not isinstance(progress[0].live.min, int) or
            isinstance(progress[0].live.min, bool) or progress[0].live.min != 0 or
            not isinstance(progress[0].live.max, int) or
            isinstance(progress[0].live.max, bool) or
            not 0 < progress[0].live.max <= 32767 or
            not isinstance(progress[0].live.value, int) or
            isinstance(progress[0].live.value, bool) or
            not progress[0].live.min <= progress[0].live.value <= progress[0].live.max or
            len(parent_start) != 1 or
            parent_start[0].enabled or parent_start[0].actionable is not False or
            not help_window.title == "Help" or
            help_window.visible or help_window.active):
        return None
    with Image.open(png) as handle:
        frame = handle.convert("RGB")
    if frame.size != (640, 480):
        return None
    crops = {name: hashlib.sha256(frame.crop(box).tobytes()).hexdigest()
             for name, (box, _digest) in COPY_SHEET_STATIC_CROPS.items()}
    if any(crops[name] != expected
           for name, (_box, expected) in COPY_SHEET_STATIC_CROPS.items()):
        return None
    bar_sha = hashlib.sha256(frame.crop(COPY_SHEET_BAR_BOX).tobytes()).hexdigest()
    return {"kind": "UPDATING_APPLE_HARD_DISK_DRIVERS", "staticCrops": crops,
            "barBox": list(COPY_SHEET_BAR_BOX), "barSha256": bar_sha,
            "controlRange": {"min": progress[0].live.min,
                             "value": progress[0].live.value,
                             "max": progress[0].live.max},
            "statusTextFromPixels": "Updating Apple hard disk drivers",
            "etaTextFromPixels": "Estimated Time Remaining: About 7 minutes"}


def advance_copy_sheet(rows: list[dict[str, object]], *,
                       nonce: str, ticks: int, now: float,
                       landmark: dict[str, object], sample: dict[str, object]) -> bool:
    """Require two fresh sheet frames ten seconds apart with organic bar movement."""
    if not rows:
        rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                     "landmark": landmark, "sample": sample})
        return False
    if (landmark["controlRange"]["min"] !=
            rows[0]["landmark"]["controlRange"]["min"] or
            landmark["controlRange"]["max"] !=
            rows[0]["landmark"]["controlRange"]["max"]):
        rows[:] = [{"nonce": nonce, "ticks": ticks, "monotonic": now,
                    "landmark": landmark, "sample": sample}]
        return False
    if (nonce == rows[-1]["nonce"] or ticks <= rows[-1]["ticks"] or
            now - rows[0]["monotonic"] < 10.0 or
            landmark["barSha256"] == rows[0]["landmark"]["barSha256"]):
        return False
    rows.append({"nonce": nonce, "ticks": ticks, "monotonic": now,
                 "landmark": landmark, "sample": sample})
    return True


def retention_progress_key(progress: object) -> str:
    """Make observer dedup state hashable without changing retained evidence."""
    def require_string_keys(value: object, active: set[int]) -> None:
        if not isinstance(value, (dict, list, tuple)):
            return
        marker = id(value)
        if marker in active:
            raise JourneyError("post-Start progress signature contains a cycle")
        active.add(marker)
        try:
            if isinstance(value, dict):
                if any(not isinstance(key, str) for key in value):
                    raise JourneyError(
                        "post-Start progress signature contains a non-string dictionary key")
                children = value.values()
            else:
                children = value
            for child in children:
                require_string_keys(child, active)
        finally:
            active.remove(marker)

    require_string_keys(progress, set())
    try:
        return json.dumps(progress, sort_keys=True, separators=(",", ":"),
                          ensure_ascii=True, allow_nan=False)
    except (TypeError, ValueError) as exc:
        raise JourneyError(f"post-Start progress signature is not canonical JSON: {exc}") from exc


def _exact_one_start_contract(receipt: dict[str, object]) -> bool:
    usb = receipt.get("usbButtonTransitions", {})
    return bool(
        receipt.get("verdict") == "INCONCLUSIVE" and
        receipt.get("scope") == "installer-one-start-copy-discovery" and
        receipt.get("copyPhase") == {
            "verdict": "INCONCLUSIVE", "uiVerdict": "INCONCLUSIVE",
            "ioVerdict": "INCONCLUSIVE",
            "reason": "first copy frontier only; install completion unmeasured"} and
        receipt.get("actions") == {"agree": 1, "disagree": 0,
                                    "startOrInstall": 1, "retries": 0} and
        usb.get("beforeStart") == {"in": 10, "out": 10, "coalesced": 0,
            "overflow": 0, "hostSelected": 1, "hostMotion": 16,
            "hostButtons": 10, "hostLockFailures": 0} and
        usb.get("after") == {"in": 12, "out": 12, "coalesced": 0,
            "overflow": 0, "hostSelected": 1, "hostMotion": 20,
            "hostButtons": 12, "hostLockFailures": 0} and
        usb.get("delta") == {"in": 2, "out": 2, "coalesced": 0,
            "overflow": 0, "hostSelected": 0, "hostMotion": 4,
            "hostButtons": 2, "hostLockFailures": 0} and
        usb.get("verdict") == "VERIFIED" and
        receipt.get("installCompletion") == "UNMEASURED" and
        receipt.get("shutdown") == {"authenticPowerdown": False,
            "processStopped": True, "dumpDone": True,
            "method": "lease-scoped wrapper termination",
            "reason": "progress/modal/opaque state is unsafe for guest shutdown"} and
        receipt.get("noForge") ==
            "one Start only; no progress, device, completion, or result state written")


def produce_one_start_control_bundle(source: Path, caller_sha256: str,
                                     destination: Path) -> dict[str, object]:
    """Own the stopped one-Start control without following its historical paths."""
    identity, data = immutable_file_snapshot(source)
    if caller_sha256 != ONE_START_RECEIPT_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("one-Start source receipt differs from banked SHA-256")
    try:
        receipt = json.loads(data)
    except json.JSONDecodeError as exc:
        raise JourneyError(f"invalid one-Start source receipt: {exc}") from exc
    if not _exact_one_start_contract(receipt):
        raise JourneyError("one-Start source semantic contract differs")
    snapshots = []
    for name, expected in ONE_START_CONTROL_OWNED.items():
        path = source if name == "receipt.json" else source.parent / f"one-start-control-{name}"
        row_identity, payload = immutable_file_snapshot(path)
        if row_identity["sha256"] != expected:
            raise JourneyError(f"preserved one-Start control differs: {name}")
        snapshots.append({"name": name, "source": path,
                          "identity": row_identity, "bytes": payload})
    destination.mkdir(parents=True, exist_ok=False)
    owned = [_write_owned_snapshot(destination, row) for row in snapshots]
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    if any(immutable_file_identity(row["source"]) != row["identity"] for row in snapshots):
        raise JourneyError("one-Start source changed during ownership transfer")
    bundle = {
        "verdict": "INCONCLUSIVE", "scope": "one-start-control-custody",
        "sourceReceiptSha256": ONE_START_RECEIPT_SHA256,
        "oneStartControl": {"verdict": "VERIFIED_CONTROL",
                            "sourceActions": {"agree": 1, "disagree": 0,
                                              "startOrInstall": 1, "retries": 0}},
        "actions": {"agree": 0, "disagree": 0, "startOrInstall": 0, "retries": 0},
        "sourceArtifactsSelfContained": True, "ownedArtifacts": owned,
        "noForge": "offline custody only; performs no guest input or result write",
    }
    out = destination / "one-start-control-bundle.json"
    with out.open("x", encoding="utf-8") as handle:
        json.dump(bundle, handle, indent=2)
        handle.write("\n")
        handle.flush()
        os.fsync(handle.fileno())
    directory_fd = os.open(destination, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    result = dict(bundle)
    result.update(receiptPath=str(out.resolve()), receiptSha256=sha256(out))
    if not recheck_one_start_control_bundle(out, result["receiptSha256"],
                                            require_banked_sha=False):
        raise JourneyError("owned one-Start control failed immediate recheck")
    return result


def recheck_one_start_control_bundle(path: Path, caller_sha256: str, *,
                                     require_banked_sha: bool = True) -> bool:
    try:
        identity, data = immutable_file_snapshot(path)
        if identity["sha256"] != caller_sha256 or (require_banked_sha and
                caller_sha256 != ONE_START_CONTROL_BUNDLE_SHA256):
            return False
        receipt = json.loads(data)
        if not (receipt.get("verdict") == "INCONCLUSIVE" and
                receipt.get("scope") == "one-start-control-custody" and
                receipt.get("sourceReceiptSha256") == ONE_START_RECEIPT_SHA256 and
                receipt.get("oneStartControl", {}).get("verdict") == "VERIFIED_CONTROL" and
                receipt.get("actions") == {"agree": 0, "disagree": 0,
                                            "startOrInstall": 0, "retries": 0} and
                receipt.get("sourceArtifactsSelfContained") is True and
                receipt.get("noForge") ==
                    "offline custody only; performs no guest input or result write"):
            return False
        rows = receipt.get("ownedArtifacts", [])
        if (len(rows) != len(ONE_START_CONTROL_OWNED) or
                len({row["name"] for row in rows}) != len(rows) or
                {row["name"]: row["identity"]["sha256"] for row in rows} !=
                ONE_START_CONTROL_OWNED):
            return False
        if any(immutable_file_identity(Path(row["path"])) != row["identity"] for row in rows):
            return False
        source_receipt = next(row for row in rows if row["name"] == "receipt.json")
        source_payload = json.loads(Path(source_receipt["path"]).read_text())
        return _exact_one_start_contract(source_payload)
    except (OSError, StopIteration, KeyError, TypeError, ValueError,
            json.JSONDecodeError, JourneyError):
        return False


def validate_one_start_control_bundle(path: Path,
                                      caller_sha256: str) -> dict[str, object]:
    identity, data = immutable_file_snapshot(path)
    if identity["sha256"] != caller_sha256 or \
            caller_sha256 != ONE_START_CONTROL_BUNDLE_SHA256 or \
            not recheck_one_start_control_bundle(path, caller_sha256):
        raise JourneyError("one-Start control bundle is INVALID")
    receipt = json.loads(data)
    snapshots = [{"name": "bundle.json", "identity": identity, "bytes": data}]
    for row in receipt["ownedArtifacts"]:
        dep_identity, dep_bytes = immutable_file_snapshot(Path(row["path"]))
        if dep_identity != row["identity"]:
            raise JourneyError("one-Start bundle owned dependency differs")
        snapshots.append({"name": f"dependency-{row['name']}",
                          "identity": dep_identity, "bytes": dep_bytes})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def validate_one_start_receipt(path: Path, caller_sha256: str) -> dict[str, object]:
    """Legacy exact-source validator; calibration production never follows these paths."""
    identity, data = immutable_file_snapshot(path)
    if caller_sha256 != ONE_START_RECEIPT_SHA256 or identity["sha256"] != caller_sha256:
        raise JourneyError("one-Start receipt differs from banked caller SHA-256")
    receipt = json.loads(data)
    if not _exact_one_start_contract(receipt):
        raise JourneyError("one-Start receipt semantic contract differs")
    paths = []
    for row in receipt["preStartCalibrationAdmission"]["ownedArtifacts"]:
        paths.append((f"calibration-{row['name']}", Path(row["path"]),
                      row["identity"]["sha256"]))
    for name, source in (("prepress-ui", receipt["prepress"]["rawUidump"]),
                         ("prepress-png", receipt["prepress"]["png"]),
                         ("held-start-png", receipt["heldStart"]["png"])):
        source_path = Path(source)
        paths.append((name, source_path, ONE_START_BANKED_EVIDENCE[name]))
    for sample in receipt.get("observed", []):
        for key in ("rawUidump", "text", "png"):
            source_path = Path(sample[key])
            name = f"observed-{sample['ordinal']}-{key}"
            paths.append((name, source_path, ONE_START_BANKED_EVIDENCE[name]))
    run_root = Path("/tmp/ss-slots/slot0/runs/20260830-072121.99563")
    paths.extend((
        ("run-boot.log", run_root / "boot.log", ONE_START_BANKED_EVIDENCE["run-boot.log"]),
        ("run-host-exclusive.json", path.parent / "host-exclusive.json",
         ONE_START_BANKED_EVIDENCE["run-host-exclusive.json"]),
    ))
    snapshots = [{"name": "receipt.json", "identity": identity, "bytes": data}]
    for name, source, expected_sha256 in paths:
        actual, payload = immutable_file_snapshot(source)
        if actual["sha256"] != expected_sha256:
            raise JourneyError(f"one-Start owned evidence changed: {name}")
        snapshots.append({"name": name, "identity": actual, "bytes": payload})
    return {"callerSha256": caller_sha256, "snapshots": snapshots}


def own_one_start_receipt(bundle: dict[str, object], artifacts: Path) -> dict[str, object]:
    owned = []
    for row in bundle["snapshots"]:
        destination = artifacts / f"one-start-control-{row['name']}"
        destination.parent.mkdir(parents=True, exist_ok=True)
        with destination.open("xb") as handle:
            handle.write(row["bytes"])
            handle.flush()
            os.fsync(handle.fileno())
        owned.append({"name": row["name"], "path": str(destination.resolve()),
                      "identity": immutable_file_identity(destination),
                      "sourceIdentity": row["identity"]})
    directory_fd = os.open(artifacts, os.O_RDONLY)
    try:
        os.fsync(directory_fd)
    finally:
        os.close(directory_fd)
    return {"verdict": "VERIFIED_CONTROL", "callerSha256": bundle["callerSha256"],
            "ownedArtifacts": owned}


def recheck_owned_one_start(provenance: dict[str, object]) -> bool:
    try:
        return (provenance.get("verdict") == "VERIFIED_CONTROL" and
                provenance.get("callerSha256") == ONE_START_CONTROL_BUNDLE_SHA256 and
                len(provenance["ownedArtifacts"]) == 29 and
                all(immutable_file_identity(Path(row["path"])) == row["identity"]
                    for row in provenance["ownedArtifacts"]))
    except (KeyError, OSError, TypeError, JourneyError):
        return False


def observe_one_start_copy(vnc: Vnc, ui: Path, proc: subprocess.Popen[str],
                           artifacts: Path, boot_log: Path,
                           prestart_rows: list[tuple[object, ...]],
                           calibration_provenance: dict[str, object], *,
                           observation_seconds: float = 60.0,
                           one_start_provenance: dict[str, object] | None = None,
                           copy_sheet_provenance: dict[str, object] | None = None,
                           stage_transition_provenance: dict[str, object] | None = None,
                           stopped_target: Path | None = None,
                           terminal_observation_seconds: float = 3300.0,
                           forward_watchdog_seconds: float = 300.0) -> dict[str, object]:
    """Issue one calibrated Start and retain, but never steer, the first frontier."""
    if (len(prestart_rows) != 2 or
            not all(exact_prestart_snapshot(row[2], Path(row[4]))
                    for row in prestart_rows) or
            prestart_rows[0][0] == prestart_rows[1][0] or
            not prestart_rows[1][1] > prestart_rows[0][1] or
            not recheck_owned_prestart_calibration(calibration_provenance)):
        raise JourneyError("live preStart state differs from owned calibration")

    # A fresh snapshot after a three-second pointer settle prevents a stale item
    # reference from turning the one permitted action into an unbounded click.
    raw_pointer(vnc, 515, 384)
    _n().time.sleep(3.0)
    prepress = _n().uidump.snapshot(ui, timeout=_n().SNAPSHOT_TIMEOUT)
    (artifacts / "installer-start-prepress-ui.json").write_text(
        json.dumps(prepress.raw, indent=2) + "\n")
    prepress_png = artifacts / "installer-start-prepress.png"
    vnc.capture(str(prepress_png))
    cursor_relocation = validate_prestart_cursor_relocation(
        Path(prestart_rows[-1][4]), prepress_png)
    prepress_nonce, prepress_ticks = prepress.nonce, prepress.raw.get("ticks")
    prepress_event = _n().recent_modal_app_event(
        boot_log, prepress, expected_modal=0, max_age_ticks=300)
    if (not exact_prestart_structure(prepress) or
            not isinstance(prepress_nonce, str) or not prepress_nonce or
            prepress_nonce in {row[0] for row in prestart_rows} or
            not isinstance(prepress_ticks, int) or isinstance(prepress_ticks, bool) or
            prepress_ticks <= prestart_rows[-1][1] or prepress_event is None):
        raise JourneyError("fresh Start prepress state differs from calibration")
    front = prepress.front_window()
    start = _n().uidump.find_item(front, type="button", text="Start")
    if (front is None or start.index != 6 or not start.enabled or
            start.actionable is not True or start.live_state != "live" or start.hidden or
            [start.rect.left, start.rect.top, start.rect.right, start.rect.bottom] !=
                [470, 374, 560, 394] or list(start.rect.center) != [515, 384]):
        raise JourneyError("reacquired Start control differs from calibration")
    held_png = artifacts / "installer-start-held.png"
    vnc.held_click_capture(515, 384, str(held_png), settle=0.0, hold=0.35)

    if one_start_provenance is not None and not recheck_owned_one_start(one_start_provenance):
        raise JourneyError("owned one-Start control failed before observation")
    sheet_control_valid = (copy_sheet_provenance is not None and
                           recheck_owned_copy_sheet(copy_sheet_provenance))
    if one_start_provenance is not None and not sheet_control_valid:
        raise JourneyError("owned copy-sheet calibration failed before observation")
    stage_control_valid = (stage_transition_provenance is not None and
                           recheck_owned_stage_transition(stage_transition_provenance))
    if stage_transition_provenance is not None and not stage_control_valid:
        raise JourneyError("owned A/B/C stage calibration failed before observation")
    retained, seen, transitions = [], set(), []
    last_retained_at = 0.0
    stable, previous = [], None
    sheet_rows: list[dict[str, object]] = []
    installing_rows: list[dict[str, object]] = []
    observed_progress_checkpoint = None
    terminal_candidate = None
    last_forward_at = _n().time.monotonic()
    target_io_observations: list[dict[str, int]] = []
    target_marker = None
    if stopped_target is not None:
        target_stat = stopped_target.stat()
        target_marker = (target_stat.st_size, target_stat.st_mtime_ns)
    unexpected = None
    deadline = _n().time.monotonic() + observation_seconds
    while _n().time.monotonic() < deadline:
        try:
            snapshot = _n().uidump.snapshot(ui, timeout=_n().SNAPSHOT_TIMEOUT)
        except TimeoutError:
            _n().time.sleep(0.25)
            continue
        ordinal = len(retained) + 1
        png = artifacts / f"installer-copy-observed-{ordinal}.png"
        vnc.capture(str(png))
        raw_bytes = json.dumps(snapshot.raw, indent=2).encode() + b"\n"
        png_digest = sha256(png)
        app_event = post_start_app_event(boot_log, snapshot, after_ticks=prepress_ticks)
        sheet = admitted_copy_sheet_landmark(
            snapshot, png, app_event, copy_sheet_provenance)
        installing = (installing_stage_landmark(snapshot, png, app_event)
                      if stage_control_valid else None)
        worker = (installer_worker_front_sheet_unobservable(snapshot)
                  if stage_control_valid else None)
        # Any intervening state—including a structurally similar sheet whose
        # static pixels drifted—breaks continuity.  A later A cannot complete
        # an earlier A across B.
        if sheet is None:
            sheet_rows = []
        if installing is None:
            installing_rows = []
        state = "INSTALLER_INSTALLING_STAGE" if installing is not None else \
            "INSTALLER_COPY_SHEET" if sheet is not None else \
            "INSTALLER_WORKER_FRONT_SHEET_UNOBSERVABLE" if worker is not None else \
            post_start_state(snapshot, app_event)
        progress = installing if installing is not None else \
            sheet if sheet is not None else _n().copy_progress_signature(snapshot)
        # Sheet landmarks are evidence dictionaries.  Canonicalize only the
        # retention/dedup key; samples and receipts retain the original object.
        signature = (state, retention_progress_key(progress), png_digest)
        now = _n().time.monotonic()
        if observed_progress_checkpoint is not None and stopped_target is not None:
            target_stat = stopped_target.stat()
            marker = (target_stat.st_size, target_stat.st_mtime_ns)
            if marker != target_marker:
                target_marker = marker
                target_io_observations.append({"size": marker[0], "mtimeNs": marker[1]})
        # Nonce/ticks change on every poll.  Retain semantic/pixel transitions
        # immediately and a periodic sample otherwise, bounding a 105-second
        # zero-input observation while preserving its first and latest state.
        state_changed = not transitions or transitions[-1]["state"] != state
        if state_changed or signature not in seen or now - last_retained_at >= 10.0:
            seen.add(signature)
            last_retained_at = now
            raw = artifacts / f"installer-copy-observed-{ordinal}-ui.json"
            text_path = artifacts / f"installer-copy-observed-{ordinal}-ui.txt"
            raw.write_bytes(raw_bytes)
            text_path.write_text(snapshot.render() + "\n")
            retained.append({"ordinal": ordinal, "rawUidump": str(raw),
                             "text": str(text_path), "png": str(png),
                             "rawSha256": sha256(raw), "pngSha256": png_digest,
                             "nonce": snapshot.nonce, "ticks": snapshot.raw.get("ticks"),
                             "appEvent": app_event, "copySheetLandmark": sheet,
                             "installingStageLandmark": installing,
                             "workerFrontSheetUnobservable": worker})
        else:
            png.unlink()
        if state_changed:
            transitions.append({"state": state, "sample": retained[-1]})
        front_now = snapshot.front_window()
        buttons = ([item.text for item in front_now.items
                    if item.type == "button" and item.actionable is True]
                   if front_now is not None else [])
        if observed_progress_checkpoint is not None and buttons in (["Quit"], ["Restart"]):
            terminal_candidate = {"verdict": "CANDIDATE_TERMINAL_UI",
                                  "buttons": buttons, "sample": retained[-1]}
            break
        if state in ("MODAL_AFTER_START", "DIALOG_AFTER_START"):
            unexpected = {"reason": state,
                          "sample": retained[-1] if retained else None}
            break
        nonce, ticks = snapshot.nonce, snapshot.raw.get("ticks")
        fresh = (isinstance(nonce, str) and bool(nonce) and
                 isinstance(ticks, int) and not isinstance(ticks, bool) and
                 ticks > prepress_ticks and nonce != prepress_nonce)
        if sheet is not None and fresh:
            if advance_copy_sheet(sheet_rows, nonce=nonce, ticks=ticks,
                                  now=now, landmark=sheet, sample=retained[-1]):
                stable = [(row["nonce"], row["ticks"], row["landmark"])
                          for row in sheet_rows]
                if stage_transition_provenance is None:
                    break
            _n().time.sleep(1.0 if state_changed else 5.0)
            continue
        if installing is not None and fresh:
            advanced = advance_installing_epoch(
                installing_rows, nonce=nonce, ticks=ticks, now=now,
                landmark=installing, sample=retained[-1])
            if advanced and observed_progress_checkpoint is None:
                stable = [(row["nonce"], row["ticks"], row["landmark"])
                          for row in installing_rows]
                observed_progress_checkpoint = freeze_observed_progress_once(
                    artifacts, observed_progress_checkpoint, installing_rows)
                deadline = now + terminal_observation_seconds
                last_forward_at = forward_watchdog_mark(
                    last_forward_at, now, authenticated=True)
            elif advanced:
                last_forward_at = forward_watchdog_mark(
                    last_forward_at, now, authenticated=True)
            if observed_progress_checkpoint is not None:
                if now - last_forward_at >= forward_watchdog_seconds:
                    terminal_candidate = {"verdict": "INCONCLUSIVE",
                                          "reason": "five-minute forward-work watchdog"}
                    break
                if len(retained) > 2048 or sum(
                        Path(row[key]).stat().st_size for row in retained
                        for key in ("rawUidump", "text", "png")) > 1_073_741_824 or \
                        shutil.disk_usage(artifacts).free < 2_147_483_648:
                    terminal_candidate = {"verdict": "INCONCLUSIVE",
                                          "reason": "observer artifact/free-space cap"}
                    break
            _n().time.sleep(1.0 if state_changed else 5.0)
            continue
        if observed_progress_checkpoint is not None:
            if now - last_forward_at >= forward_watchdog_seconds:
                terminal_candidate = {"verdict": "INCONCLUSIVE",
                                      "reason": "five-minute forward-work watchdog"}
                break
            if len(retained) > 2048 or sum(
                    Path(row[key]).stat().st_size for row in retained
                    for key in ("rawUidump", "text", "png")) > 1_073_741_824 or \
                    shutil.disk_usage(artifacts).free < 2_147_483_648:
                terminal_candidate = {"verdict": "INCONCLUSIVE",
                                      "reason": "observer artifact/free-space cap"}
                break
            _n().time.sleep(1.0 if state_changed else 5.0)
            continue
        if progress is not None and fresh and previous == progress and stable and \
                nonce != stable[-1][0] and ticks > stable[-1][1]:
            stable.append((nonce, ticks, progress))
            break
        stable = [(nonce, ticks, progress)] if progress is not None and fresh else []
        previous = progress
        _n().time.sleep(0.25)

    # Stop/Cancel/progress and opaque states are not safe guest-shutdown frontiers.
    # Terminate only this lease-owned wrapper; do not click any newly exposed control.
    proc.terminate()
    proc.wait(timeout=30.0)
    if observed_progress_checkpoint is not None:
        checkpoint_path = Path(observed_progress_checkpoint["path"])
        checkpoint_identity, checkpoint_bytes = immutable_file_snapshot(checkpoint_path)
        if (checkpoint_identity["sha256"] != observed_progress_checkpoint["sha256"] or
                json.loads(checkpoint_bytes) != observed_progress_checkpoint["receipt"]):
            raise JourneyError("immutable observed-copy checkpoint changed after banking")
    stopped_catalog = None
    if stopped_target is not None:
        try:
            target_receipt, prerequisite = stopped_target_evidence(stopped_target)
            stopped_catalog = {"verdict": "CANDIDATE_STOPPED_TARGET_FACTS",
                               "target": target_receipt,
                               "memoryPrerequisite": prerequisite}
        except (OSError, KeyError, TypeError, ValueError, JourneyError) as exc:
            stopped_catalog = {"verdict": "INCONCLUSIVE", "reason": str(exc)}
    final_text = boot_log.read_text(errors="replace")
    before_start_usb = {**EXACT_ZERO_ACTION_USB, "in": 10, "out": 10,
                        "hostMotion": 16, "hostButtons": 10}
    try:
        usb_after = parse_usb_button_transitions(final_text)
        usb_delta = validate_single_usb_button_transition(before_start_usb, usb_after)
        usb_verdict = "VERIFIED" if (
            usb_after["in"] == 12 and usb_after["out"] == 12 and
            usb_after["hostButtons"] == 12 and usb_after["hostMotion"] >= 16
        ) else "INCONCLUSIVE"
    except JourneyError as exc:
        usb_after, usb_delta, usb_verdict = ({"error": str(exc)}, None, "INCONCLUSIVE")
    try:
        io = copy_io_delta(final_text,
            ata_baseline=(ONE_START_ATA_CONTROL if one_start_provenance is not None
                          else ATA_SLAVE_BASELINE),
            atapi_baseline=(ONE_START_ATAPI_CONTROL if one_start_provenance is not None
                            else ATAPI_COPY_BASELINE))
    except JourneyError as exc:
        io = {"verdict": "INCONCLUSIVE", "reason": str(exc)}
    io.update({"role": "CORROBORATIVE_ONLY",
               "cannotPromoteWithout": ["VERIFIED_OBSERVED_COPY_PROGRESS",
                                         "USB10_TO_12"]})
    control_valid = (one_start_provenance is None or
                     recheck_owned_one_start(one_start_provenance))
    sheet_control_valid = (copy_sheet_provenance is not None and
                           recheck_owned_copy_sheet(copy_sheet_provenance))
    ui_verdict = ("VERIFIED_OBSERVED_COPY_PROGRESS" if
                  observed_progress_checkpoint is not None and sheet_control_valid and
                  stage_control_valid
                  else "INCONCLUSIVE")
    nested = ("VERIFIED_OBSERVED_COPY_PHASE" if
              ui_verdict == "VERIFIED_OBSERVED_COPY_PROGRESS" and
              io.get("verdict") == "VERIFIED_COPY_IO" and usb_verdict == "VERIFIED" and
              recheck_owned_prestart_calibration(calibration_provenance) and control_valid and
              sheet_control_valid
              and stage_control_valid
              else "INCONCLUSIVE")
    return {"verdict": "INCONCLUSIVE", "scope": "installer-one-start-copy-discovery",
            "copyPhase": {"verdict": nested, "uiVerdict": ui_verdict,
                          "ioVerdict": io.get("verdict"),
                          "reason": "first copy frontier only; install completion unmeasured"},
            "preStartCalibrationAdmission": {**calibration_provenance,
                "postCleanupValidation": ("VERIFIED" if
                    recheck_owned_prestart_calibration(calibration_provenance) else "INVALID")},
            "prepress": {"rawUidump": str(artifacts / "installer-start-prepress-ui.json"),
                         "png": str(prepress_png), "index": 6,
                         "rect": [470, 374, 560, 394], "center": [515, 384],
                         "settleSeconds": 3.0, "nonce": prepress_nonce,
                         "ticks": prepress_ticks, "modalZeroAppEvent": prepress_event,
                         "cursorRelocation": cursor_relocation},
            "heldStart": {"png": str(held_png), "settleSeconds": 0.0,
                          "holdSeconds": 0.35},
            "observed": retained,
            "transitions": transitions,
            "oneStartControlAdmission": (None if one_start_provenance is None else {
                **one_start_provenance,
                "postCleanupValidation": "VERIFIED" if control_valid else "INVALID"}),
            "copySheetCalibrationAdmission": (None if copy_sheet_provenance is None else {
                **copy_sheet_provenance,
                "postCleanupValidation": "VERIFIED" if sheet_control_valid else "INVALID"}),
            "stageTransitionCalibrationAdmission": (
                None if stage_transition_provenance is None else {
                    **stage_transition_provenance,
                    "postCleanupValidation": "VERIFIED" if
                        recheck_owned_stage_transition(stage_transition_provenance) else "INVALID"}),
            "observationOutcome": (unexpected["reason"] if unexpected else
                "terminal-candidate" if terminal_candidate and
                    terminal_candidate.get("verdict") == "CANDIDATE_TERMINAL_UI" else
                "verified-observed-copy-progress" if observed_progress_checkpoint else
                "bounded-timeout"),
            "stableProgress": {
                "count": len(stable), "nonces": [row[0] for row in stable],
                "ticks": [row[1] for row in stable],
                "copySheet": {"requiredSeparationSeconds": 10.0,
                    "barChanged": (len(sheet_rows) == 2 and
                        sheet_rows[0]["landmark"]["barSha256"] !=
                        sheet_rows[1]["landmark"]["barSha256"]),
                    "separationSeconds": (sheet_rows[1]["monotonic"] -
                        sheet_rows[0]["monotonic"] if len(sheet_rows) == 2 else None),
                    "rows": sheet_rows}},
            "unexpected": unexpected,
            "observedCopyProgressCheckpoint": observed_progress_checkpoint,
            "terminalCandidate": terminal_candidate,
            "targetWriteObservations": {
                "role": "CORROBORATIVE_ONLY_NOT_WATCHDOG_OR_COPY_ACCEPTANCE",
                "rows": target_io_observations},
            "stoppedTargetEvidence": stopped_catalog,
            "actions": {"agree": 1, "disagree": 0,
                        "startOrInstall": 1, "retries": 0},
            "usbButtonTransitions": {"beforeStart": before_start_usb,
                "after": usb_after, "delta": usb_delta,
                "expectedButtonCounters": {"in": 12, "out": 12, "hostButtons": 12},
                "verdict": usb_verdict},
            "deviceDelta": io,
            "shutdown": {"authenticPowerdown": False,
                         "processStopped": proc.poll() is not None,
                         "dumpDone": "[DUMP-DONE]" in final_text,
                         "method": "lease-scoped wrapper termination",
                         "reason": "progress/modal/opaque state is unsafe for guest shutdown"},
            "installCompletion": "UNMEASURED",
            "noForge": "one Start only; no progress, device, completion, or result state written"}


def advance_held_post_convergence(state: dict[str, object], *, nonce: str,
                                  ticks: int, signature: object,
                                  sample: object) -> bool:
    rows = state.get("rows", [])
    if (state.get("previous") == signature and rows and
            nonce != rows[-1][0] and ticks > rows[-1][1]):
        rows.append(sample)
        state["rows"] = rows
        return True
    state["rows"] = [sample]
    state["previous"] = signature
    return False

