"""Stopped golden-journey witness, distinct from authoritative engine admission."""
from __future__ import annotations

import fcntl
import json
import os
import re
import stat
from pathlib import Path

from sse2e.library_manifest import read_manifest
from sse2e import nvram_storage as storage
from sse2e.session import reset_ack_count


class WitnessUnmeasured(RuntimeError):
    pass


def read_json(path: Path) -> dict:
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("duplicate NVRAM witness JSON field")
            result[key] = value
        return result
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "rb") as stream:
        metadata = os.fstat(stream.fileno())
        if not stat.S_ISREG(metadata.st_mode) or metadata.st_nlink != 1 or metadata.st_size > 16384:
            raise ValueError("NVRAM witness needs a bounded regular JSON file")
        value = json.loads(stream.read(16385), object_pairs_hook=unique)
        if not isinstance(value, dict):
            raise ValueError("NVRAM witness JSON must be an object")
        return value


_MAX_BOOT_LOG_BYTES = 64 * 1024 * 1024
_SAME_PID_RESET_REBIND = "[RESTART] machine reset/rebind complete"
_SAME_PID_NVRAM_RETAIN = "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained"


def _is_plain_int(value: object) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _read_bounded_boot_log(path: Path) -> bytes:
    """Read a regular boot.log non-blockingly so a FIFO or runaway file cannot hang verify()."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    except OSError as exc:
        raise WitnessUnmeasured(f"golden boot log unreadable: {exc}") from exc
    with os.fdopen(fd, "rb") as stream:
        metadata = os.fstat(stream.fileno())
        if not stat.S_ISREG(metadata.st_mode) or metadata.st_size > _MAX_BOOT_LOG_BYTES:
            raise WitnessUnmeasured("golden boot log needs a bounded regular file")
        raw = stream.read(_MAX_BOOT_LOG_BYTES + 1)
        if len(raw) > _MAX_BOOT_LOG_BYTES:
            raise WitnessUnmeasured("golden boot log exceeds bounded read cap")
        return raw


def service_packet(packet: dict, *, nonce: str, vm_id: str, expected_on: bool) -> list[dict]:
    if (not nonce or packet.get("nonce") != nonce or packet.get("schema") != 1
            or packet.get("vmId") != vm_id or packet.get("expectedOn") is not expected_on):
        raise WitnessUnmeasured("native service witness is not this golden stage/VM/choice")
    restart_mode = packet.get("restartMode", "same-pid")
    if restart_mode != "same-pid":
        raise WitnessUnmeasured("native service witness has unsupported restartMode")
    samples = packet.get("samples")
    if not isinstance(samples, list) or len(samples) != 2:
        raise WitnessUnmeasured("native service needs both sides of guest Restart")
    for sample, leg in zip(samples, ("before-restart", "after-restart")):
        if (not isinstance(sample, dict) or sample.get("leg") != leg
                or sample.get("verdict") == "UNMEASURED"):
            raise WitnessUnmeasured("native service reading is unmeasured or out of order")
        value = sample.get("serviceValue", "")
        if (sample.get("verdict") != "PASS" or sample.get("expectedOn") is not expected_on
                or not isinstance(value, str) or not re.fullmatch("[0-9a-f]{8}", value)
                or (value != "00000000") != expected_on):
            raise ValueError("native service contradicts the golden route")
        if (not isinstance(sample.get("snapshotNonce"), str) or not sample["snapshotNonce"]
                or not isinstance(sample.get("bootLog"), str)):
            raise WitnessUnmeasured("native service omitted its snapshot/run binding")
        boot_path = Path(sample["bootLog"])
        direct_rust_log = (
            boot_path.parent.name == "logs"
            and boot_path.suffix == ".log"
            and boot_path.parent.parent.name == vm_id
        )
        if not boot_path.is_absolute() or (boot_path.name != "boot.log" and not direct_rust_log):
            raise WitnessUnmeasured("native service omitted its snapshot/run binding")
    if samples[0]["snapshotNonce"] == samples[1]["snapshotNonce"]:
        raise WitnessUnmeasured("native service reused its old request or emulator generation")
    # Under same-pid Restart (#3360), both legs share one emulator process and boot.log;
    # require strictly growing byte offsets so verify() proves the in-process reset
    # happened strictly between them.
    if samples[0]["bootLog"] != samples[1]["bootLog"]:
        raise WitnessUnmeasured("same-pid native service samples did not share one boot log")
    b0 = samples[0].get("bootLogBytes")
    b1 = samples[1].get("bootLogBytes")
    if not (_is_plain_int(b0) and _is_plain_int(b1) and 0 < b0 < b1):
        raise WitnessUnmeasured("same-pid native service lacks strictly growing bootLogBytes")
    return samples


def verify(library: Path, artifacts: Path, *, nonce: str, expected_on: bool) -> dict:
    profiles = read_manifest(library)
    if len(profiles) != 1:
        raise WitnessUnmeasured("native golden witness needs its one isolated VM")
    profile = profiles[0]
    vm_id = profile.get("id", "")
    if not isinstance(vm_id, str) or Path(vm_id).name != vm_id or not vm_id.endswith(".sheepvm"):
        raise WitnessUnmeasured("native golden VM id is not an owned bundle name")
    packet = read_json(artifacts / "native-nvram-lifecycle.json")
    samples = service_packet(packet, nonce=nonce, vm_id=vm_id, expected_on=expected_on)
    restart_mode = "same-pid"
    binding = profile.get("native_nvram_device")
    if expected_on != bool(binding and not profile.get("native_nvram_disabled", False)):
        raise ValueError("native golden profile does not match the selected route")
    # Check in-process Reset ordering for BOTH expected_on=True and expected_on=False
    # before the expected_on=False early return (never touching state.v1 when Off).
    raw = _read_bounded_boot_log(Path(samples[0]["bootLog"]))
    b0 = samples[0]["bootLogBytes"]
    b1 = samples[1]["bootLogBytes"]
    if len(raw) < b1:
        raise WitnessUnmeasured("same-pid boot log is shorter than recorded bootLogBytes")
    pre = raw[:b0].decode("utf-8", errors="replace")
    post = raw[b0:b1].decode("utf-8", errors="replace")
    if _SAME_PID_RESET_REBIND in pre or _SAME_PID_RESET_REBIND not in post:
        raise WitnessUnmeasured("same-pid boot log lacks in-process reset/rebind between samples")
    if not reset_ack_count(post):
        raise WitnessUnmeasured("same-pid boot log lacks authentic guest RESET between samples")
    same_pid_full_text = raw.decode("utf-8", errors="replace")
    same_pid_post_text = post
    result = {"schema": 1, "nonce": nonce, "vmId": vm_id,
              "expectedOn": expected_on, "restartMode": restart_mode, "samples": samples}
    if not expected_on:
        # Off deliberately works without reading a retained damaged namespace.
        result.update(verdict="PASS", retained_native_state_not_read=True)
        return result
    if not isinstance(binding, str) or not re.fullmatch("[0-9a-f]{32}", binding):
        raise ValueError("golden native device binding is malformed")
    bundle = library / vm_id
    fd = os.open(bundle / ".storage.lock", os.O_RDWR | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise WitnessUnmeasured("golden app still owns the native bundle") from exc
        held, named = os.fstat(fd), os.lstat(bundle / ".storage.lock")
        if (not stat.S_ISREG(held.st_mode) or held.st_nlink != 1 or named.st_nlink != 1
                or (held.st_dev, held.st_ino) != (named.st_dev, named.st_ino)):
            raise WitnessUnmeasured("golden stopped-bundle lock identity changed")
        state = bundle / "nvram-state"
        identity, journal, receipt = [read_json(state / name) for name in
            ("identity.json", "creation.json", "creation-committed.json")]
        if (set(identity) != {"schema", "id", "machine_contract", "format_version",
                             "envelope_version", "store_layout", "context_sha256"}
                or identity.get("schema") != 1 or identity.get("format_version") != 1
                or identity.get("envelope_version") != 1 or identity.get("store_layout") != 2
                or identity.get("machine_contract") != "core99-mt28f008b3-bottom-x8-v1"
                or identity.get("context_sha256") != storage.CONTEXT
                or set(journal) != {"schema", "provenance", "identity", "transaction"}
                or journal.get("schema") != 1 or journal.get("provenance") != "explicit-new-vm-v1"
                or not re.fullmatch("[0-9a-f]{32}", journal.get("transaction", ""))
                or set(receipt) != {"schema", "id", "transaction", "machine_contract", "format_version",
                                   "context_sha256", "store_generation", "store_payload_sha256"}
                or identity.get("id") != binding or journal.get("identity") != identity
                or receipt.get("schema") != 1 or receipt.get("id") != binding
                or receipt.get("transaction") != journal.get("transaction")
                or receipt.get("store_generation") != 1
                or receipt.get("context_sha256") != storage.CONTEXT
                or receipt.get("machine_contract") != identity.get("machine_contract")
                or receipt.get("format_version") != 1
                or not re.fullmatch("[0-9a-f]{64}", receipt.get("store_payload_sha256", ""))):
            raise ValueError("golden engine creation receipt does not match its binding")
        decoded = storage.inspect(state / "state.v1", binding)
        if (decoded["host_generation"] <= 1 or decoded["selected_bank"] is None
                or decoded["partition_error"] or decoded["hiliteRGB"] is None):
            raise ValueError("golden native Store lacks a durable guest-authored APL bank")
        hits = re.findall(r"^\[NVRAM-NATIVE-WIRE\] OWNER admitted generation=(\d+) ",
                          same_pid_full_text, re.M)
        if len(hits) != 1:
            raise WitnessUnmeasured("golden native same-pid run lacks one actual owner admission")
        if _SAME_PID_NVRAM_RETAIN not in same_pid_post_text:
            raise WitnessUnmeasured("same-pid boot log lacks native NVRAM restart owner-retention marker")
        gen = int(hits[0])
        if not 1 <= gen <= decoded["host_generation"]:
            raise ValueError("golden owner/Store generations contradict the Restart sequence")
        generations = [gen]
        (artifacts / "native-owner-0.log").write_text(same_pid_full_text)
        result.update(verdict="PASS", creation_receipt=receipt, storage=decoded,
                      owner_generations=generations,
                      limit="receipt generation1 attests genesis, not current bytes or unique startup-reader attribution")
        return result
    finally:
        os.close(fd)
