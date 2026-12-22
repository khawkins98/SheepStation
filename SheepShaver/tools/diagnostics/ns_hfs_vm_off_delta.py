#!/usr/bin/env python3
"""Fail-closed raw-image gate for a four-endpoint HFS+ VM-Off disk delta.

The CLI reparses and hashes every raw image; caller-authored endpoint receipts
are never authority.  A PASS proves only a complete final-state disk delta.
Agency and ordering still require an external transcript and frame evidence.
"""

import argparse
import hashlib
import json
import os
import secrets
import stat
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path

_DIAG = str(Path(__file__).resolve().parent)
if _DIAG not in sys.path:
    sys.path.insert(0, _DIAG)

import ns_hfs_disk_receipt as disk

SCHEMA = "newsheep-hfs-vm-off-endpoint-v1"
EXIT_REJECT = 5
# Truth Protocol reserves 4 for a complete measurement that cannot adjudicate.
EXIT_INCONCLUSIVE = 4
# 6 is this tool's documented extension for invocation/runtime input failures.
EXIT_FAIL = 3
EXIT_INPUT = 6
DEFAULT_CAPS = {"individual": 40, "u1": 40, "n": 4,
                "classes": {"wrapper MDB": 2, "HFS+ VH": 2,
                            "allocation bitmap": 33, "catalog": 2}}
ALLOWED_CLASSES = set(DEFAULT_CAPS["classes"])
POLICY_SCHEMA = "newsheep-hfs-vm-off-policy-v1"
# At 4096 sectors, retained binary old+new material is 4 MiB; hex encoding is about 8 MiB,
# plus JSON overhead. This is a memory-safety ceiling, not an acceptance budget.
MAX_ENUM_CHANGED_SECTORS = 4096
# Review lock: only flip after the full raw invariant/negative matrix is complete.
RAW_PASS_ENABLED = True
VH_FIELDS = {32: "fileCount", 36: "folderCount", 48: "freeBlocks",
             52: "nextAllocation", 64: "nextCatalogID", 68: "writeCount"}
VH_CALIBRATABLE_FIELDS = {20: "modifyDate", 24: "backupDate", 28: "checkedDate",
                         52: "nextAllocation", 68: "writeCount"}
MDB_CALIBRATABLE_FIELDS = {6: (4, "drLsMod"), 70: (4, "drWrCnt")}


class GateError(ValueError):
    pass


class InconclusiveError(RuntimeError):
    pass


class RawImage:
    """Immutable-by-contract reader used by the authoritative endpoint producer."""

    def __init__(self, path):
        self.path = Path(path)
        flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
        try:
            self.fd = os.open(self.path, flags)
        except OSError as exc:
            raise GateError(f"cannot open raw image {path}: {exc}") from exc
        self.before = os.fstat(self.fd)
        if (not stat.S_ISREG(self.before.st_mode) or not self.before.st_size or
                self.before.st_size % disk.SECTOR):
            self.close()
            raise GateError(f"raw image {path} is not a nonempty whole-sector regular file")
        self.size = self.before.st_size

    def close(self):
        if getattr(self, "fd", None) is not None:
            after = os.fstat(self.fd)
            changed = any(getattr(self.before, field) != getattr(after, field)
                          for field in ("st_dev", "st_ino", "st_size", "st_mtime_ns"))
            os.close(self.fd)
            self.fd = None
            if changed:
                raise GateError("raw image changed before close-time verification")

    def __enter__(self):
        return self

    def __exit__(self, _type, _value, _traceback):
        self.close()

    def read(self, offset, length, what="data"):
        disk.checked_span(offset, length, self.size, what)
        value = os.pread(self.fd, length, offset)
        if len(value) != length:
            raise GateError(f"truncated {what}")
        return value

    def identity(self):
        digest = hashlib.sha256()
        for offset in range(0, self.size, 1024 * 1024):
            digest.update(self.read(offset, min(1024 * 1024, self.size - offset),
                                    "whole-image hash"))
        after = os.fstat(self.fd)
        fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns")
        if any(getattr(self.before, field) != getattr(after, field) for field in fields):
            raise GateError("raw image changed while being read")
        return {"path": str(self.path.resolve()), "size": after.st_size,
                "mtimeNs": after.st_mtime_ns, "dev": after.st_dev, "ino": after.st_ino,
                "sha256": digest.hexdigest()}


def _canonical_inventory(volume, items=None):
    result = []
    for item in volume.catalog_inventory() if items is None else items:
        result.append({key: value for key, value in item.items()
                       if key not in ("recordSpan", "recordPhysicalSpans")})
    return result


def _catalog_raw_facts(volume, items):
    facts = {}
    for item in items:
        span, raw = item["recordSpan"], item["recordSpan"].raw
        key_length = disk.be16(raw, 0)
        value_at = 2 + key_length + (key_length & 1)
        fact = {"raw": raw, "recordPhysicalSpans": item["recordPhysicalSpans"],
                "forkPhysicalSpans": {}}
        if item["type"] == "file":
            for fork_name, relative in (("dataFork", 88), ("resourceFork", 168)):
                start = span.fork_logical_start + value_at + relative
                fact["forkPhysicalSpans"][fork_name] = volume.fork_physical_spans(
                    volume.catalog, start, start + 80, f"catalog {fork_name} field")
        facts[item["cnid"]] = fact
    return facts


def _volume_header_pair(primary, alternate):
    """Authenticate the repair header without treating it as the live-volume authority."""
    if len(primary) != disk.SECTOR or len(alternate) != disk.SECTOR:
        raise GateError("volume header is not one complete sector")
    # TN1150 defines the alternate header as a repair copy which may be stale while the primary
    # is live.  It is therefore a consistency check, never a selector.  Compare only identity and
    # allocation geometry: signature/version, block geometry, and all five special-file forks.
    scalar_geometry = ((0, 2, "signature"), (2, 2, "version"),
                       (40, 4, "blockSize"), (44, 4, "totalBlocks"))
    fork_geometry = ((112, "allocationFile"), (192, "extentsFile"),
                     (272, "catalogFile"), (352, "attributesFile"),
                     (432, "startupFile"))
    for offset, size, name in scalar_geometry:
        if primary[offset:offset + size] != alternate[offset:offset + size]:
            raise GateError(f"primary/alternate HFS+ {name} differs")
    for offset, name in fork_geometry:
        if primary[offset:offset + 80] != alternate[offset:offset + 80]:
            raise GateError(f"primary/alternate HFS+ {name} geometry differs")
    copies = []
    for label, raw in (("primary", primary), ("alternate", alternate)):
        if disk.be16(raw, 0) not in (0x482B, 0x4858) or disk.be16(raw, 2) < 4:
            raise GateError(f"invalid {label} HFS+ volume header")
        attributes, journal_info = disk.be32(raw, 4), disk.be32(raw, 12)
        copies.append({"sha256": hashlib.sha256(raw).hexdigest(),
                       "attributes": attributes, "journalInfoBlock": journal_info})
    # Only the primary describes current volume state.  Rejecting stale journal fields in the
    # repair copy would turn a legitimate alternate header into a false filesystem verdict.
    if copies[0]["attributes"] & 0x00002000 or copies[0]["journalInfoBlock"]:
        raise GateError("primary HFS+ journal absence is not verified")
    for copy, raw in zip(copies, (primary, alternate)):
        unmounted = bool(copy["attributes"] & 0x00000100)
        inconsistent = bool(copy["attributes"] & 0x00000800)
        copy["unmountedBitSet"] = unmounted
        copy["bootVolumeInconsistent"] = inconsistent
        copy["cleanUnmounted"] = unmounted and not inconsistent
        copy["cleanUnmountReasons"] = (["unmounted-bit-set"] if unmounted else
                                        ["unmounted-bit-clear"])
        if inconsistent:
            copy["cleanUnmountReasons"].append("boot-volume-inconsistent-bit-set")
        copy["specialForkSha256"] = {
            name: hashlib.sha256(raw[offset:offset + 80]).hexdigest()
            for offset, name in fork_geometry}
    differences = [offset for offset, pair in enumerate(zip(primary, alternate))
                   if pair[0] != pair[1]]
    return {"primary": copies[0], "alternate": copies[1],
            "differentByteOffsets": differences,
            "alternateRole": "repair-only",
            "geometryConsistent": True,
            "requiredGeometryRanges": [[0, 4], [40, 48], [112, 512]]}


def _resolve_classic_blessing(finder, inventory):
    """Resolve the primary VH's Mac OS 8/9 blessing against the catalog."""
    by_cnid = {item["cnid"]: item for item in inventory}
    blessed_folder = by_cnid.get(finder[3])
    blessed_systems = [item for item in inventory
                       if item["type"] == "file" and item["name"] == "System" and
                       item["parentCNID"] == finder[3]]
    if (not finder[3] or blessed_folder is None or
            blessed_folder["type"] != "folder" or
            blessed_folder["name"] != "System Folder" or
            blessed_folder["path"] != "/System Folder" or
            len(blessed_systems) != 1 or
            blessed_systems[0]["path"] != "/System Folder/System"):
        raise GateError("primary Finder-info does not resolve one blessed System Folder/System pair")
    blessed_system = blessed_systems[0]
    return {"systemFolderCNID": finder[3], "systemCNID": blessed_system["cnid"],
            "systemFolderPath": blessed_folder["path"],
            "systemPath": blessed_system["path"], "finderInfoIndex": 3}


def produce_raw_endpoint(path):
    """Re-parse one raw image; caller-authored endpoint JSON is never an authority input."""
    reader = RawImage(path)
    try:
        parts = disk.parse_apm(reader)
        _part, volume, rejected = disk.select_volume(reader, parts, None)
        primary_vh = reader.read(volume.vh_sector * disk.SECTOR, disk.SECTOR, "primary VH")
        alternate_vh = reader.read(volume.alt_vh_sector * disk.SECTOR, disk.SECTOR, "alternate VH")
        vh_pair = _volume_header_pair(primary_vh, alternate_vh)
        raw_inventory = volume.catalog_inventory()
        catalog_raw_facts = _catalog_raw_facts(volume, raw_inventory)
        inventory = _canonical_inventory(volume, raw_inventory)
        catalog_detailed = disk.btree_record_spans(volume.read_fork(volume.catalog, "catalog"),
                                                   "catalog")
        vm_matches = [x for x in inventory if x["cnid"] == 2783]
        vm = None
        if vm_matches:
            item = vm_matches[0]
            if item["type"] != "file" or item["path"] != "/VM Storage":
                raise GateError("CNID 2783 is not the root VM Storage file")
            fork = item["dataFork"]
            vm = {"cnid": 2783, "path": item["path"], "size": fork["size"],
                  "totalBlocks": fork["totalBlocks"], "extents": fork["extents"],
                  "extentCoverage": fork["extentCoverage"],
                  "usesExtentsOverflow": fork["extentCoverage"] != "full",
                  "duplicateCNID": False, "duplicateName": False}
        vm_record_spans = []
        for item in raw_inventory:
            if item["cnid"] == 2783:
                vm_record_spans = item["recordPhysicalSpans"]
        attributes_fork = disk.parse_fork(primary_vh, 352)
        startup_fork = disk.parse_fork(primary_vh, 432)
        for name, fork in (("attributes", attributes_fork), ("startup", startup_fork)):
            volume._validate_file_fork(fork, f"{name} system fork")
            if sum(x.count for x in fork.extents) != fork.total_blocks:
                raise GateError(f"{name} system fork primary extents are incomplete")
        finder = [disk.be32(primary_vh, 80 + index * 4) for index in range(8)]
        # TN1150 assigns finderInfo[3] to the Mac OS 8/9 System Folder. finderInfo[1] is
        # unrelated and is commonly zero, so infer no System-file identity from it.  Instead,
        # require exactly one direct child named System in the authenticated catalog.
        blessing = _resolve_classic_blessing(finder, inventory)
        layout = {"partitions": [{key: part[key] for key in
                                   ("index", "start", "blocks", "name", "type")}
                                  for part in parts],
                  "mainIndex": _part["index"], "mainName": _part["name"],
                  "base": volume.base, "hfsEnd": volume.hfs_end,
                  "blockSize": volume.block_size, "totalBlocks": volume.total_blocks,
                  "catalogFork": [[x.start, x.count] for x in volume.catalog.extents],
                  "allocationFork": [[x.start, x.count] for x in volume.allocation.extents],
                  "driverDescriptorSha256": hashlib.sha256(
                      reader.read(0, disk.SECTOR, "driver descriptor")).hexdigest(),
                  "apmEntrySha256": [hashlib.sha256(reader.read(
                      part["index"] * disk.SECTOR, disk.SECTOR,
                      f"APM entry {part['index']}")).hexdigest() for part in parts],
                  "p8WholeSha256": next((hashlib.sha256(reader.read(
                      part["start"] * disk.SECTOR, part["blocks"] * disk.SECTOR,
                      "p8 whole partition")).hexdigest() for part in parts
                      if part["index"] == 8), None),
                  "p6Blessed": True, "blessing": blessing,
                  "p8Probe": any(x["index"] == 8 and x["name"] == "FileMappingProbe"
                                 for x in parts),
                  "rejectedCandidates": rejected}
        canonical = json.dumps(inventory, sort_keys=True, separators=(",", ":")).encode()
        allocation_raw = volume.read_fork(volume.allocation, "allocation bitmap")
        wrapper_headers = None
        if volume.wrapper_mdb_sector is not None:
            wrapper_headers = {
                "primarySha256": hashlib.sha256(reader.read(
                    volume.wrapper_mdb_sector * disk.SECTOR, disk.SECTOR,
                    "primary wrapper MDB")).hexdigest(),
                "alternateSha256": hashlib.sha256(reader.read(
                    volume.alt_wrapper_mdb_sector * disk.SECTOR, disk.SECTOR,
                    "alternate wrapper MDB")).hexdigest()}
        primary_lifecycle = vh_pair["primary"]
        return {"schema": SCHEMA, "journalAbsent": True,
                "cleanUnmounted": primary_lifecycle["cleanUnmounted"],
                "unmountedBitSet": primary_lifecycle["unmountedBitSet"],
                "bootVolumeInconsistent": primary_lifecycle["bootVolumeInconsistent"],
                "cleanUnmountReasons": primary_lifecycle["cleanUnmountReasons"],
                "identity": reader.identity(),
                "layout": layout, "volume": dict(volume.counters), "vmStorage": vm,
                "volumeHeaders": vh_pair,
                "wrapperHeaders": wrapper_headers,
                "catalogState": hashlib.sha256(canonical).hexdigest(),
                "allocationState": hashlib.sha256(allocation_raw).hexdigest(),
                "catalogInventory": inventory, "_volume": volume, "_reader": reader,
                "_parts": parts, "_catalogDetailed": catalog_detailed,
                "_catalogRawInventory": raw_inventory,
                "_catalogRawFacts": catalog_raw_facts,
                "_vmRecordPhysicalSpans": vm_record_spans,
                "_attributesFork": attributes_fork, "_startupFork": startup_fork,
                "_allocationRaw": allocation_raw, "_sectors": {}}
    except disk.ReceiptError as exc:
        reader.close()
        raise GateError(f"malformed raw HFS+ image: {exc}") from exc
    except Exception:
        reader.close()
        raise


def _integer(value, what):
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise GateError(f"{what} must be a nonnegative integer")
    return value


def _owner_key(rec):
    owner = rec["owner"]
    return json.dumps({"class": rec["class"], "kind": owner.get("kind"),
                       "cnid": owner.get("cnid"), "path": owner.get("path"),
                       "fork": owner.get("fork")}, sort_keys=True, separators=(",", ":"))


def _identity(ep, where):
    ident = ep.get("identity")
    required = ("path", "size", "mtimeNs", "dev", "ino", "sha256")
    if not isinstance(ident, dict) or any(k not in ident for k in required):
        raise GateError(f"{where}: incomplete input identity")
    if not isinstance(ident["sha256"], str) or len(ident["sha256"]) != 64:
        raise GateError(f"{where}: invalid SHA256 identity")
    for key in ("size", "mtimeNs", "dev", "ino"):
        _integer(ident[key], f"{where} identity {key}")
    return ident


def _content_identity(ep, where):
    identity = _identity(ep, where)
    return {"size": identity["size"], "sha256": identity["sha256"]}


def _artifact_hash(artifact):
    unsigned = {k: v for k, v in artifact.items() if k != "sha256"}
    raw = json.dumps(unsigned, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(raw).hexdigest()


def _canonical_bytes(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _public_endpoint(endpoint):
    identity = endpoint["identity"]
    return {key: value for key, value in endpoint.items() if not key.startswith("_") and
            key != "identity"} | {"contentIdentity": {"size": identity["size"],
                                                       "sha256": identity["sha256"]}}


def _endpoint_receipt_hash(endpoint):
    return hashlib.sha256(_canonical_bytes(_public_endpoint(endpoint))).hexdigest()


def _tool_provenance():
    tool = Path(__file__).resolve()
    blob = hashlib.sha256(tool.read_bytes()).hexdigest()
    try:
        git_head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=tool.parent,
                                  check=True, capture_output=True, text=True).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        git_head = "unavailable"
    policy = {"schema": POLICY_SCHEMA, "caps": DEFAULT_CAPS,
              "sectorBytes": disk.SECTOR, "rawOwnershipRequired": True}
    return {"binding": {"toolSha256": blob, "policy": policy,
                         "policySha256": hashlib.sha256(_canonical_bytes(policy)).hexdigest()},
            "advisory": {"gitHead": git_head}}


def enumerate_raw_delta(left, right, chunk_bytes=1024 * 1024):
    """Independently scan every byte and retain directional material for every changed sector."""
    if left.size != right.size or left.size % disk.SECTOR:
        raise GateError("raw delta requires equal whole-sector image sizes")
    if chunk_bytes < disk.SECTOR or chunk_bytes % disk.SECTOR:
        raise GateError("raw delta chunk must be sector aligned")
    rows = []
    for offset in range(0, left.size, chunk_bytes):
        length = min(chunk_bytes, left.size - offset)
        old_chunk = left.read(offset, length, "old raw-delta chunk")
        new_chunk = right.read(offset, length, "new raw-delta chunk")
        for within in range(0, length, disk.SECTOR):
            old = old_chunk[within:within + disk.SECTOR]
            new = new_chunk[within:within + disk.SECTOR]
            if len(old) != disk.SECTOR or len(new) != disk.SECTOR:
                raise GateError("raw delta encountered a partial sector")
            if old == new:
                continue
            if len(rows) >= MAX_ENUM_CHANGED_SECTORS:
                raise GateError(
                    f"raw changed-sector count exceeds hard cap {MAX_ENUM_CHANGED_SECTORS}")
            changed = [index for index, pair in enumerate(zip(old, new)) if pair[0] != pair[1]]
            rows.append({"sector": (offset + within) // disk.SECTOR,
                         "old": old.hex(), "new": new.hex(), "changedOffsets": changed})
    return {"imageBytes": left.size, "sectorBytes": disk.SECTOR,
            "scannedSectors": left.size // disk.SECTOR, "changedSectors": rows,
            "complete": True}


def enforce_raw_caps(source, deltas, treatment=None):
    """Apply acceptance caps to complete raw sector sets, never advisory endpoint labels."""
    sets = {name: {row["sector"] for row in delta["changedSectors"]}
            for name, delta in deltas.items()}
    d1a, d1b = sets["sourceToQ1a"], sets["sourceToQ1b"]
    if len(d1a) > DEFAULT_CAPS["individual"] or len(d1b) > DEFAULT_CAPS["individual"]:
        raise GateError("D1 exceeds compiled 40-sector cap")
    if len(d1a | d1b) > DEFAULT_CAPS["u1"]:
        raise GateError("U1 exceeds compiled 40-sector cap")
    if treatment is not None:
        d2 = {row["sector"] for row in treatment["changedSectors"]}
        sets["sourceToQ2"] = d2
        if len(d2) > DEFAULT_CAPS["individual"]:
            raise GateError("D2 exceeds compiled 40-sector cap")
        if len(d2 - (d1a | d1b)) > DEFAULT_CAPS["n"]:
            raise GateError("N exceeds compiled 4-sector cap")
    intervals = disk.ownership(source["_parts"], source["_volume"])
    starts = [row[0] for row in intervals]
    for name, sectors in sets.items():
        counts = Counter(disk.interval_label(intervals, sector, starts) for sector in sectors)
        for label, count in counts.items():
            if count > DEFAULT_CAPS["classes"].get(label, 0):
                raise GateError(f"{name} class {label} exceeds compiled cap")


def _vm_blocks(record):
    if record is None:
        return set()
    blocks = set()
    for start, count in record["extents"]:
        blocks.update(range(start, start + count))
    if len(blocks) != record["totalBlocks"]:
        raise GateError("VM Storage extents are overlapping or incomplete")
    return blocks


def _allocation_bit(raw, block):
    if block < 0 or block // 8 >= len(raw):
        raise GateError("allocation block is outside allocation bitmap")
    return bool(raw[block // 8] & (1 << (7 - block % 8)))


def _named_field(offset, fields, width=4):
    for start, name in fields.items():
        if start <= offset < start + width:
            return name
    return None


def _catalog_byte_owner(endpoint, absolute):
    matches = []
    for item in endpoint["_catalogRawInventory"]:
        if any(span["start"] <= absolute < span["end"]
               for span in item["recordPhysicalSpans"]):
            matches.append(item)
    if len(matches) != 1:
        return None
    item = matches[0]
    return {"cnid": item["cnid"], "type": item["type"], "name": item["name"]}


def _fork_owner_states(endpoint):
    volume, states = endpoint["_volume"], {}
    for name, fork in (("system:allocation", volume.allocation),
                       ("system:extents", volume.extents),
                       ("system:catalog", volume.catalog),
                       ("system:attributes", endpoint["_attributesFork"]),
                       ("system:startup", endpoint["_startupFork"])):
        if not fork.total_blocks:
            continue
        if sum(x.count for x in fork.extents) != fork.total_blocks:
            raise GateError(f"{name} fork lacks full primary extent coverage")
        states[name] = {"extents": [[x.start, x.count] for x in fork.extents],
                        "record": {"logicalSize": fork.logical_size,
                                   "totalBlocks": fork.total_blocks,
                                   "extents": [[x.start, x.count] for x in fork.extents]},
                        "blocks": _vm_blocks({"extents": [[x.start, x.count]
                                                           for x in fork.extents],
                                              "totalBlocks": fork.total_blocks})}
    for item in endpoint["catalogInventory"]:
        if item["type"] != "file":
            continue
        for fork_name in ("dataFork", "resourceFork"):
            fork = item[fork_name]
            if fork["extentCoverage"] != "full":
                raise GateError(f"CNID {item['cnid']} {fork_name} is partial/overflow-dependent")
            if not fork["totalBlocks"]:
                continue
            owner = f"cnid:{item['cnid']}:{fork_name}"
            if owner in states:
                raise GateError(f"duplicate authoritative allocation owner {owner}")
            states[owner] = {"extents": fork["extents"], "record": item,
                             "blocks": _vm_blocks({"extents": fork["extents"],
                                                   "totalBlocks": fork["totalBlocks"]})}
    block_owner = {}
    for owner, state in states.items():
        for block in state["blocks"]:
            if block in block_owner:
                raise GateError(f"allocation block {block} is shared by named forks")
            block_owner[block] = owner
    return states, block_owner


def _allocation_logical_byte(endpoint, absolute):
    volume, logical = endpoint["_volume"], 0
    for extent in volume.allocation.extents:
        start = volume.base + extent.start * volume.block_size
        size = extent.count * volume.block_size
        if start <= absolute < start + size:
            return logical + absolute - start
        logical += size
    raise GateError("allocation bitmap byte is outside complete primary extents")


def calibrate_allocation_arm(source, endpoint):
    source_states, _source_owners = _fork_owner_states(source)
    endpoint_states, _endpoint_owners = _fork_owner_states(endpoint)
    if set(source_states) != set(endpoint_states):
        raise InconclusiveError("Q1 named fork creation/deletion is not preregistered")
    expected, objects = set(), {}
    for owner in sorted(source_states):
        old, new = source_states[owner], endpoint_states[owner]
        if old["extents"] == new["extents"]:
            continue
        if owner.startswith("cnid:2783:"):
            raise GateError("VM allocation object is variable across Q1 controls")
        for block in old["blocks"] - new["blocks"]:
            expected.add((block, True, False, owner))
        for block in new["blocks"] - old["blocks"]:
            expected.add((block, False, True, owner))
        objects[owner] = {"sourceState": {"record": old["record"],
                                           "extents": old["extents"]},
                          "endpointState": {"record": new["record"],
                                             "extents": new["extents"]}}
    actual = set()
    old_map, new_map = source["_allocationRaw"], endpoint["_allocationRaw"]
    for block in range(source["_volume"].total_blocks):
        old, new = _allocation_bit(old_map, block), _allocation_bit(new_map, block)
        if old == new:
            continue
        candidates = [entry for entry in expected if entry[:3] == (block, old, new)]
        if len(candidates) != 1:
            raise GateError(f"Q1 allocation bit {block} lacks unique named-fork explanation")
        actual.add(candidates[0])
    if actual != expected:
        raise GateError("Q1 named-fork extent delta lacks exact allocation-bit realization")
    return {"objects": objects,
            "bitDelta": [{"block": block, "old": old, "new": new, "owner": owner}
                         for block, old, new, owner in sorted(actual)]}


def admit_q2_nonvm(source, q2, raw_calibration):
    source_states, _ = _fork_owner_states(source)
    q2_states, _ = _fork_owner_states(q2)
    if set(source_states) != set(q2_states):
        raise InconclusiveError("Q2 named fork creation/deletion is unsupported")
    arm_a = raw_calibration["q1a"]["allocation"]["objects"]
    arm_b = raw_calibration["q1b"]["allocation"]["objects"]
    admitted, frozen_expected = {}, set()
    for owner in sorted(source_states):
        old, new = source_states[owner], q2_states[owner]
        if old["record"] == new["record"] and old["extents"] == new["extents"]:
            continue
        if owner.startswith("cnid:2783:"):
            continue
        if owner not in arm_a or owner not in arm_b:
            raise InconclusiveError(f"Q2 non-VM change {owner} was not present in both controls")
        if arm_a[owner]["endpointState"] != arm_b[owner]["endpointState"]:
            raise GateError(f"Q1 controls disagree on frozen endpoint for {owner}")
        q2_state = {"record": new["record"], "extents": new["extents"]}
        if q2_state != arm_a[owner]["endpointState"]:
            raise GateError(f"Q2 {owner} does not reproduce frozen control endpoint")
        for block in old["blocks"] - new["blocks"]:
            frozen_expected.add((block, True, False, owner))
        for block in new["blocks"] - old["blocks"]:
            frozen_expected.add((block, False, True, owner))
        admitted[owner] = q2_state
    arm_a_bytes = {(x["absoluteByte"], x["old"], x["new"]): x["owner"]
                   for x in raw_calibration["q1a"]["bytes"]}
    arm_b_bytes = {(x["absoluteByte"], x["old"], x["new"]): x["owner"]
                   for x in raw_calibration["q1b"]["bytes"]}
    companion = {key: arm_a_bytes[key] for key in arm_a_bytes.keys() & arm_b_bytes.keys()
                 if arm_a_bytes[key] == arm_b_bytes[key]}
    net_released = sum(1 if old and not new else -1
                       for _block, old, new, _owner in frozen_expected)
    return {"objects": admitted, "expectedBits": frozen_expected,
            "netReleasedBlocks": net_released, "companionBytes": companion,
            "frozenSourceToEndpointBits": frozen_expected}


def verify_catalog_semantic_stability(source, q2, admitted_nonvm):
    before = {item["cnid"]: item for item in source["catalogInventory"]}
    after = {item["cnid"]: item for item in q2["catalogInventory"]}
    if set(before) != set(after):
        raise InconclusiveError("catalog create/delete unsupported without thread/index proof")
    admitted = set(admitted_nonvm["objects"])
    for cnid in sorted(before):
        old, new = before[cnid], after[cnid]
        if cnid == 2783:
            immutable = ("parentCNID", "name", "type", "path", "resourceFork")
            if any(old[key] != new[key] for key in immutable):
                raise GateError("VM Storage non-data-fork semantics changed")
        elif old["type"] == "folder":
            if old != new:
                raise GateError(f"folder CNID {cnid} changed")
        else:
            for key in ("parentCNID", "name", "type", "path"):
                if old[key] != new[key]:
                    raise GateError(f"non-VM CNID {cnid} semantic field {key} changed")
            for fork_name in ("dataFork", "resourceFork"):
                if old[fork_name] == new[fork_name]:
                    continue
                owner = f"cnid:{cnid}:{fork_name}"
                if owner not in admitted:
                    raise GateError(f"non-VM fork {owner} changed outside frozen endpoint")
        old_raw = bytearray(source["_catalogRawFacts"][cnid]["raw"])
        new_raw = bytearray(q2["_catalogRawFacts"][cnid]["raw"])
        if len(old_raw) != len(new_raw):
            raise GateError(f"catalog record length changed for CNID {cnid}")
        key_length = disk.be16(old_raw, 0)
        value_at = 2 + key_length + (key_length & 1)
        allowed_forks = []
        if cnid == 2783:
            allowed_forks.append("dataFork")
        else:
            allowed_forks.extend(owner.rsplit(":", 1)[1] for owner in admitted
                                 if owner.startswith(f"cnid:{cnid}:"))
        for fork_name in allowed_forks:
            relative = 88 if fork_name == "dataFork" else 168
            old_raw[value_at + relative:value_at + relative + 80] = bytes(80)
            new_raw[value_at + relative:value_at + relative + 80] = bytes(80)
        if old_raw != new_raw:
            raise GateError(f"raw immutable catalog fields changed for CNID {cnid}")

    def undecoded_records(endpoint):
        rows = []
        for span in endpoint["_catalogDetailed"]["records"]:
            raw = span.raw
            key_length = disk.be16(raw, 0)
            value_at = 2 + key_length + (key_length & 1)
            record_type = disk.be16(raw, value_at) if value_at + 2 <= len(raw) else -999
            if record_type not in (1, 2):
                rows.append(hashlib.sha256(raw).hexdigest())
        return sorted(rows)
    if undecoded_records(source) != undecoded_records(q2):
        raise GateError("catalog thread or unsupported record changed")
    return {"completeWithinDecodedRecordTypes": True,
            "threadAndFullIndexProof": False,
            "deletionSupported": False}


def calibrate_q1_raw(source, q1a, q1b, deltas):
    """Freeze exact named non-VM lifecycle bytes; never calibrate generic regions."""
    arms, changed_objects = {}, {}
    for arm, endpoint, delta in (("q1a", q1a, deltas["sourceToQ1a"]),
                                 ("q1b", q1b, deltas["sourceToQ1b"])):
        allocation_calibration = calibrate_allocation_arm(source, endpoint)
        intervals = disk.ownership(source["_parts"], source["_volume"])
        starts, envelope = [x[0] for x in intervals], []
        objects = set()
        for row in delta["changedSectors"]:
            label = disk.interval_label(intervals, row["sector"], starts)
            for within in row["changedOffsets"]:
                absolute = row["sector"] * disk.SECTOR + within
                old_byte = row["old"][within * 2:within * 2 + 2]
                new_byte = row["new"][within * 2:within * 2 + 2]
                owner = None
                if label == "catalog":
                    before = _catalog_byte_owner(source, absolute)
                    after = _catalog_byte_owner(endpoint, absolute)
                    if before != after or before is None:
                        raise GateError("Q1 catalog structural or record relocation is inadmissible")
                    if before["cnid"] == 2783:
                        raise GateError("VM catalog object is variable across Q1 controls")
                    fork_owners = []
                    for candidate, fork_name in ((source, "source"), (endpoint, "endpoint")):
                        fact = candidate["_catalogRawFacts"].get(before["cnid"])
                        if fact is None:
                            continue
                        for named_fork, spans in fact["forkPhysicalSpans"].items():
                            if any(span["start"] <= absolute < span["end"] for span in spans):
                                fork_owners.append(named_fork)
                    if len(set(fork_owners)) != 1:
                        raise GateError("Q1 catalog byte is not in one named fork descriptor")
                    owner = f"catalog-fork:{before['cnid']}:{fork_owners[0]}"
                elif label == "HFS+ VH":
                    if 352 <= within < 432:
                        owner = "system-fork:attributes"
                    elif 432 <= within < 512:
                        owner = "system-fork:startup"
                    else:
                        field = _named_field(within, VH_CALIBRATABLE_FIELDS)
                        if field is None:
                            raise GateError(
                                f"Q1 HFS+ VH byte {within} is not a named lifecycle field")
                        owner = f"vh-field:{field}"
                elif label == "wrapper MDB":
                    field = None
                    for start, (size, name) in MDB_CALIBRATABLE_FIELDS.items():
                        if start <= within < start + size:
                            field = name
                    if field is None:
                        raise GateError(f"Q1 wrapper MDB byte {within} is not a named lifecycle field")
                    sector = row["sector"]
                    if sector == source["_volume"].wrapper_mdb_sector:
                        location = "primary"
                    elif sector == source["_volume"].alt_wrapper_mdb_sector:
                        location = "alternate"
                    else:
                        raise GateError("wrapper MDB change has unknown physical location")
                    owner = f"wrapper-{location}-field:{field}"
                elif label == "allocation bitmap":
                    logical_byte = _allocation_logical_byte(source, absolute)
                    old_value, new_value = int(old_byte, 16), int(new_byte, 16)
                    owners = {entry["owner"] for entry in allocation_calibration["bitDelta"]
                              if entry["block"] // 8 == logical_byte}
                    if not owners:
                        raise GateError("Q1 bitmap byte lacks named-fork bit attribution")
                    owner = "allocation-bits:" + ",".join(sorted(owners))
                else:
                    raise GateError(f"Q1 change has non-calibratable class {label}")
                objects.add(owner)
                envelope.append({"absoluteByte": absolute, "old": old_byte,
                                 "new": new_byte, "owner": owner})
        arms[arm] = {"bytes": envelope, "allocation": allocation_calibration}
        changed_objects[arm] = objects
        if getattr(source["_volume"], "wrapper_mdb_sector", None) is not None:
            for location, sector in (("primary", source["_volume"].wrapper_mdb_sector),
                                     ("alternate", source["_volume"].alt_wrapper_mdb_sector)):
                base = sector * disk.SECTOR
                new_attr = disk.be16(endpoint["_reader"].read(base + 10, 2, "wrapper drAtrb"), 0)
                if not new_attr & 0x0100:
                    raise GateError(f"wrapper {location} is not terminal clean/unmounted")
                for offset, (_size, field) in MDB_CALIBRATABLE_FIELDS.items():
                    old_value = disk.be32(source["_reader"].read(
                        base + offset, 4, f"wrapper {field}"), 0)
                    new_value = disk.be32(endpoint["_reader"].read(
                        base + offset, 4, f"wrapper {field}"), 0)
                    if new_value < old_value:
                        raise GateError(f"wrapper {location} {field} moved backward or wrapped")
    common = changed_objects["q1a"] & changed_objects["q1b"]
    by_owner = {}
    for arm in ("q1a", "q1b"):
        for entry in arms[arm]["bytes"]:
            by_owner.setdefault(entry["owner"], {}).setdefault(arm, []).append(
                (entry["absoluteByte"], entry["new"]))
    states = {}
    for owner in sorted(changed_objects["q1a"] | changed_objects["q1b"]):
        if owner not in common:
            states[owner] = "changedOneControl"
        elif sorted(by_owner[owner]["q1a"]) == sorted(by_owner[owner]["q1b"]):
            states[owner] = "changedBothSameEndpoint"
        else:
            states[owner] = "changedDifferentEndpoints"
    return {"q1a": arms["q1a"], "q1b": arms["q1b"],
            "objects": states,
            "exactByteEnvelope": True, "genericClassAllowance": False}


def verify_vm_relocation(old_endpoint, new_endpoint, admitted_nonvm=None):
    admitted_nonvm = admitted_nonvm or {"expectedBits": set(), "netReleasedBlocks": 0,
                                        "objects": {}}
    old, new = (_full_vm(old_endpoint.get("vmStorage"), "Q1"),
                _full_vm(new_endpoint.get("vmStorage"), "Q2"))
    if old is None or old["cnid"] != 2783:
        raise GateError("Q1 lacks authenticated VM Storage CNID 2783")
    if new is None:
        raise InconclusiveError(
            "VM Storage deletion unsupported: catalog thread/index reconstruction is unproven")
    if new["cnid"] != old["cnid"]:
        raise GateError("VM Storage CNID replacement is forbidden")
    if new["totalBlocks"] >= old["totalBlocks"] or new["size"] > old["size"]:
        raise GateError("VM-Off requires strict block shrink")
    old_blocks, new_blocks = _vm_blocks(old), _vm_blocks(new)
    old_map, new_map = old_endpoint["_allocationRaw"], new_endpoint["_allocationRaw"]
    total_blocks = old_endpoint["_volume"].total_blocks
    if new_endpoint["_volume"].total_blocks != total_blocks:
        raise GateError("allocation geometry changed")
    flips = set()
    for block in range(total_blocks):
        before, after = _allocation_bit(old_map, block), _allocation_bit(new_map, block)
        if before != after:
            flips.add((block, before, after))
    expected_vm = ({(block, True, False) for block in old_blocks - new_blocks} |
                   {(block, False, True) for block in new_blocks - old_blocks})
    expected_nonvm = {(block, old_bit, new_bit)
                      for block, old_bit, new_bit, _owner in admitted_nonvm["expectedBits"]}
    if expected_vm & expected_nonvm:
        raise GateError("VM and admitted non-VM allocation changes overlap")
    if flips != expected_vm | expected_nonvm:
        raise GateError("allocation flips do not exactly conserve VM Storage relocation")
    if any(not _allocation_bit(old_map, block) or not _allocation_bit(new_map, block)
           for block in old_blocks & new_blocks):
        raise GateError("overlapping VM Storage blocks must remain allocated")
    old_volume, new_volume = old_endpoint["volume"], new_endpoint["volume"]
    vm_released = old["totalBlocks"] - new["totalBlocks"]
    released = vm_released + admitted_nonvm["netReleasedBlocks"]
    if new_volume["freeBlocks"] - old_volume["freeBlocks"] != released:
        raise GateError("freeBlocks delta does not equal released VM Storage blocks")
    expected_files = 0
    if new_volume["fileCount"] - old_volume["fileCount"] != expected_files:
        raise GateError("fileCount delta disagrees with VM Storage lifecycle")
    if new_volume["folderCount"] != old_volume["folderCount"]:
        raise GateError("folderCount changed during VM Storage lifecycle")
    if new_volume["nextCatalogID"] != old_volume["nextCatalogID"]:
        raise GateError("nextCatalogID changed")
    return {"transition": "shrunk-relocated",
            "oldBlocks": len(old_blocks), "newBlocks": len(new_blocks),
            "releasedBlocks": released, "vmReleasedBlocks": vm_released,
            "nonVmReleasedBlocks": admitted_nonvm["netReleasedBlocks"],
            "admittedNonVmObjects": sorted(admitted_nonvm["objects"]),
            "oldOnly": sorted(old_blocks - new_blocks),
            "newOnly": sorted(new_blocks - old_blocks),
            "overlap": sorted(old_blocks & new_blocks)}


def classify_treatment_bytes(old_endpoint, new_endpoint, delta, admitted_nonvm=None):
    """Classify every changed byte; parser region labels are advisory, policy is local."""
    if delta.get("complete") is not True:
        raise GateError("directional enumeration is incomplete")
    intervals = disk.ownership(old_endpoint["_parts"], old_endpoint["_volume"])
    starts = [x[0] for x in intervals]
    admitted_nonvm = admitted_nonvm or {"objects": {}}
    permitted_catalog = []
    for endpoint in (old_endpoint, new_endpoint):
        vm_fact = endpoint.get("_catalogRawFacts", {}).get(2783)
        if vm_fact is not None:
            for span in vm_fact["forkPhysicalSpans"].get("dataFork", []):
                permitted_catalog.append((span, "vm-catalog-dataFork"))
        for owner in admitted_nonvm["objects"]:
            if not owner.startswith("cnid:"):
                continue
            _prefix, cnid_text, fork_name = owner.split(":", 2)
            fact = endpoint.get("_catalogRawFacts", {}).get(int(cnid_text))
            if fact is not None:
                for span in fact["forkPhysicalSpans"].get(fork_name, []):
                    permitted_catalog.append((span, f"admitted-{owner}"))
    counts = Counter()
    partitioned = set()
    for row in delta["changedSectors"]:
        sector = row["sector"]
        label = disk.interval_label(intervals, sector, starts)
        for within in row["changedOffsets"]:
            absolute = sector * disk.SECTOR + within
            old_byte = row["old"][within * 2:within * 2 + 2]
            new_byte = row["new"][within * 2:within * 2 + 2]
            companion_key = (absolute, old_byte, new_byte)
            if companion_key in admitted_nonvm.get("companionBytes", {}):
                owner = "companion:" + admitted_nonvm["companionBytes"][companion_key]
                counts[owner] += 1
                partitioned.add(absolute)
                continue
            if label == "allocation bitmap":
                owner = "vm-allocation-candidate"
            elif label == "catalog":
                owners = [owner for span, owner in permitted_catalog
                          if span["start"] <= absolute < span["end"]]
                if len(set(owners)) != 1:
                    raise GateError(
                        f"catalog byte {absolute} is structural, immutable, or ambiguous")
                owner = owners[0]
            elif label == "HFS+ VH":
                local = within
                field = _named_field(local, VH_FIELDS)
                if field is None:
                    raise GateError(f"HFS+ VH byte {local} is default-deny")
                if field not in ("fileCount", "freeBlocks"):
                    raise InconclusiveError(
                        f"novel HFS+ VH {field} is not an identical-both-control endpoint")
                owner = f"vh-field:{field}"
            elif label == "wrapper MDB":
                if any(start <= within < start + size
                       for start, (size, _name) in MDB_CALIBRATABLE_FIELDS.items()):
                    raise InconclusiveError(
                        "novel wrapper lifecycle counter is not an identical-both-control endpoint")
                raise GateError(f"wrapper MDB byte {within} is default-deny")
            else:
                # DDR/APM/p8/wrapper/extents-overflow/user data/blessing/thread and every
                # unrecognized region remain hard default-deny until separately authenticated.
                raise GateError(f"changed byte {absolute} has forbidden class {label}")
            counts[owner] += 1
            if absolute in partitioned:
                raise GateError(f"changed byte {absolute} has ambiguous treatment ownership")
            partitioned.add(absolute)
    expected_count = sum(len(row["changedOffsets"]) for row in delta["changedSectors"])
    if len(partitioned) != expected_count:
        raise GateError("source-to-Q2 changed-byte partition is incomplete or non-unique")
    relocation = verify_vm_relocation(old_endpoint, new_endpoint, admitted_nonvm)
    return {"complete": True, "partitionedChangedBytes": len(partitioned),
            "changedByteOwnership": dict(sorted(counts.items())),
            "relocation": relocation,
            "scope": ("final-state bytes prove what changed; agency and ordering require "
                      "external transcript/frame evidence")}


def build_sealed_gate(source, q1a, q1b, frozen_at_ns=None, nonce=None):
    calibration = freeze_gate(source, q1a, q1b, frozen_at_ns=frozen_at_ns)
    provenance = _tool_provenance()
    roles = {role: {"contentSha256": endpoint["identity"]["sha256"],
                    "size": endpoint["identity"]["size"],
                    "receiptSha256": _endpoint_receipt_hash(endpoint)}
             for role, endpoint in (("source", source), ("q1a", q1a), ("q1b", q1b))}
    deltas = {"sourceToQ1a": enumerate_raw_delta(source["_reader"], q1a["_reader"]),
              "sourceToQ1b": enumerate_raw_delta(source["_reader"], q1b["_reader"])}
    delta_hashes = {name: hashlib.sha256(_canonical_bytes(delta)).hexdigest()
                    for name, delta in deltas.items()}
    enforce_raw_caps(source, deltas)
    raw_calibration = calibrate_q1_raw(source, q1a, q1b, deltas)
    artifact = {"schema": "newsheep-hfs-vm-off-sealed-gate-v1",
                "frozenAtNs": calibration["frozenAtNs"],
                "nonce": nonce or secrets.token_hex(32), "roles": roles,
                "calibration": calibration, "controlDeltas": deltas,
                "controlDeltaSha256": delta_hashes,
                "rawCalibration": raw_calibration,
                "tool": provenance}
    artifact["sha256"] = _artifact_hash(artifact)
    return artifact


def validate_sealed_gate(gate, source, q1a, q1b):
    if gate.get("schema") != "newsheep-hfs-vm-off-sealed-gate-v1":
        raise GateError("sealed gate schema mismatch")
    if gate.get("sha256") != _artifact_hash(gate):
        raise GateError("sealed gate hash mismatch")
    if gate.get("tool", {}).get("binding") != _tool_provenance()["binding"]:
        raise GateError("sealed gate tool bytes or compiled policy mismatch")
    expected = {role: {"contentSha256": endpoint["identity"]["sha256"],
                       "size": endpoint["identity"]["size"],
                       "receiptSha256": _endpoint_receipt_hash(endpoint)}
                for role, endpoint in (("source", source), ("q1a", q1a), ("q1b", q1b))}
    if gate.get("roles") != expected:
        raise GateError("sealed gate raw role or receipt mismatch")
    reproduced = {"sourceToQ1a": enumerate_raw_delta(source["_reader"], q1a["_reader"]),
                  "sourceToQ1b": enumerate_raw_delta(source["_reader"], q1b["_reader"])}
    if gate.get("controlDeltas") != reproduced:
        raise GateError("sealed gate control delta mismatch")
    reproduced_hashes = {name: hashlib.sha256(_canonical_bytes(delta)).hexdigest()
                         for name, delta in reproduced.items()}
    if gate.get("controlDeltaSha256") != reproduced_hashes:
        raise GateError("sealed gate control enumeration hash mismatch")
    if gate.get("rawCalibration") != calibrate_q1_raw(source, q1a, q1b, reproduced):
        raise GateError("sealed gate raw calibration mismatch")
    validate_gate(gate["calibration"])
    return gate


def atomic_write_gate(path, artifact):
    destination = Path(path)
    payload = _canonical_bytes(artifact) + b"\n"
    temporary = destination.with_name(f".{destination.name}.{secrets.token_hex(16)}.tmp")
    fd = None
    try:
        fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "wb") as stream:
            fd = None
            stream.write(payload); stream.flush(); os.fsync(stream.fileno())
        # link() publishes the already-fsynced inode atomically and, unlike replace(), fails if
        # another freezer won the destination name. Evidence gates are immutable once named.
        os.link(temporary, destination)
        temporary.unlink()
    finally:
        if fd is not None:
            os.close(fd)
        try:
            temporary.unlink()
        except FileNotFoundError:
            pass


def freeze_gate(source, q1a, q1b, *, frozen_at_ns=None):
    _same_layout((source, q1a, q1b))
    _check_q1_agreement(q1a, q1b)
    d1a, d1b = changed(source, q1a), changed(source, q1b)
    u1 = d1a | d1b
    if max(len(d1a), len(d1b)) > DEFAULT_CAPS["individual"] or len(u1) > DEFAULT_CAPS["u1"]:
        raise GateError("Q1 calibration exceeds predeclared caps")
    states = {"unchangedBoth": [], "changedBothSameEndpoint": [],
              "changedDifferentEndpoints": []}
    variable = set()
    # The legacy model classifies observed deltas only; raw whole-image coverage is provided
    # exclusively by enumerate_raw_delta and must never be inferred from this set.
    for sector in sorted(u1):
        raw0 = source["_sectors"][sector]["raw"]
        rawa = q1a["_sectors"][sector]["raw"]
        rawb = q1b["_sectors"][sector]["raw"]
        if rawa == raw0 and rawb == raw0:
            state = "unchangedBoth"
        elif rawa == rawb:
            state = "changedBothSameEndpoint"
        else:
            state = "changedDifferentEndpoints"
            rec = q1a["_sectors"][sector]
            if rec["owner"].get("cnid") == 2783 or rec["owner"].get("path") == "/VM Storage":
                raise GateError("VM allow-list object is drift-variable in Q1")
            variable.add(_owner_key(rec))
        states[state].append(sector)
    artifact = {
        "schema": "newsheep-hfs-vm-off-calibration-v1",
        "frozenAtNs": frozen_at_ns if frozen_at_ns is not None else time.time_ns(),
        "inputs": {"source": _content_identity(source, "source"),
                   "q1a": _content_identity(q1a, "q1a"),
                   "q1b": _content_identity(q1b, "q1b")},
        "layout": source["layout"], "caps": DEFAULT_CAPS, "states": states,
        "benignVariableObjects": sorted(variable),
        "measured": {"D1a": len(d1a), "D1b": len(d1b), "U1": len(u1),
                     "classCounts": _class_caps(q1a, u1, DEFAULT_CAPS, "U1")},
    }
    artifact["sha256"] = _artifact_hash(artifact)
    return artifact


def validate_gate(artifact):
    if artifact.get("schema") != "newsheep-hfs-vm-off-calibration-v1":
        raise GateError("calibration schema mismatch")
    if artifact.get("sha256") != _artifact_hash(artifact):
        raise GateError("calibration hash mismatch")
    return artifact


def changed(left, right):
    keys = set(left["_sectors"]) | set(right["_sectors"])
    missing = [x for x in keys if x not in left["_sectors"] or x not in right["_sectors"]]
    if missing:
        raise GateError(f"endpoint sector coverage differs at {missing[0]}")
    return {x for x in keys if left["_sectors"][x]["raw"] != right["_sectors"][x]["raw"]}


def _same_layout(endpoints):
    first = endpoints[0]["layout"]
    for ep in endpoints[1:]:
        if ep["layout"] != first:
            raise GateError("APM/layout, p6 blessing, or p8 identity changed")
    if first.get("p6Blessed") is not True or first.get("p8Probe") is not True:
        raise GateError("layout does not verify blessed p6 and FileMappingProbe p8")


def _full_vm(record, where):
    if record is None:
        return None
    required = ("cnid", "path", "size", "totalBlocks", "extents", "extentCoverage")
    if any(x not in record for x in required):
        raise GateError(f"{where}: incomplete VM Storage record")
    if record["extentCoverage"] != "full" or record.get("usesExtentsOverflow") is not False:
        raise GateError(f"{where}: partial or extents-overflow-dependent VM Storage")
    if record["path"] != "/VM Storage" or record.get("duplicateCNID") or record.get("duplicateName"):
        raise GateError(f"{where}: ambiguous VM Storage identity")
    return record


def _check_q1_agreement(q1a, q1b):
    # Lifecycle counters may legitimately drift between controls.  VM identity and the parsed
    # catalog/allocation states may not: calibrating those would teach the gate to excuse the
    # very transition it is intended to measure.
    for key in ("vmStorage", "catalogState", "allocationState"):
        if q1a.get(key) != q1b.get(key):
            raise GateError(f"Q1 endpoints disagree on {key}")


def _class_caps(ep, sectors, caps, label):
    counts = Counter(ep["_sectors"][s]["class"] for s in sectors)
    for cls, count in counts.items():
        maximum = caps["classes"].get(cls, 0)
        if count > maximum:
            raise GateError(f"{label}: {cls} count {count} exceeds {maximum}")
    return dict(sorted(counts.items()))


def _only_vm_owners(ep, sectors, label, benign=()):
    for sector in sectors:
        rec = ep["_sectors"][sector]
        cls, owner = rec["class"], rec["owner"]
        if cls in ("catalog", "allocation bitmap"):
            if owner.get("cnid") != 2783 or owner.get("path") != "/VM Storage":
                if _owner_key(rec) not in benign:
                    raise GateError(f"{label}: sector {sector} is not uniquely owned by CNID 2783")
        elif owner.get("kind") not in ("volume-counter", "wrapper-counter"):
            raise GateError(f"{label}: sector {sector} has non-VM ownership")


def _allocation_direction(before, after, sectors):
    for sector in sectors:
        lrec, rrec = before["_sectors"][sector], after["_sectors"][sector]
        if lrec["class"] != "allocation bitmap":
            continue
        for old, new in zip(lrec["raw"], rrec["raw"]):
            if new & ~old:
                raise GateError(f"allocation sector {sector} contains a 0->1 bit")


def _vm_transition(before, after):
    old = _full_vm(before.get("vmStorage"), "Q1")
    new = _full_vm(after.get("vmStorage"), "Q2")
    if old is None:
        raise GateError("Q1 has no VM Storage to disable")
    if new is None:
        transition = "deleted"
    else:
        if new["cnid"] != old["cnid"] or new["cnid"] != 2783:
            raise GateError("VM-Off replaced the VM Storage CNID")
        if new["size"] > old["size"] or new["totalBlocks"] > old["totalBlocks"]:
            raise GateError("VM-Off created or grew VM Storage")
        transition = "shrunk-or-deallocated"
    delta = after["volume"]
    base = before["volume"]
    free_delta = delta["freeBlocks"] - base["freeBlocks"]
    file_delta = delta["fileCount"] - base["fileCount"]
    if free_delta < 0 or file_delta not in (0, -1):
        raise GateError("VM-Off counters have forbidden direction")
    if delta["nextCatalogID"] != base["nextCatalogID"]:
        raise GateError("VM-Off changed nextCatalogID")
    return transition, {"freeBlocks": free_delta, "fileCount": file_delta,
                        "nextCatalogID": 0}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    freeze = sub.add_parser("freeze")
    freeze.add_argument("source_raw"); freeze.add_argument("q1a_raw"); freeze.add_argument("q1b_raw")
    freeze.add_argument("--out", required=True, metavar="GATE")
    check = sub.add_parser("check")
    check.add_argument("gate"); check.add_argument("source_raw"); check.add_argument("q1a_raw")
    check.add_argument("q1b_raw"); check.add_argument("q2_raw")
    args = parser.parse_args(argv)
    endpoints = []
    try:
        if args.command == "freeze":
            endpoints = [produce_raw_endpoint(x) for x in
                         (args.source_raw, args.q1a_raw, args.q1b_raw)]
            result = build_sealed_gate(*endpoints)
            atomic_write_gate(args.out, result)
            result = {"verdict": "FROZEN", "gate": str(Path(args.out)),
                      "gateSha256": result["sha256"]}
        else:
            try:
                artifact = json.loads(Path(args.gate).read_text(encoding="utf-8"))
            except (OSError, UnicodeError, json.JSONDecodeError) as exc:
                raise GateError(f"cannot read calibration: {exc}") from exc
            endpoints = [produce_raw_endpoint(x) for x in
                         (args.source_raw, args.q1a_raw, args.q1b_raw, args.q2_raw)]
            artifact = validate_sealed_gate(artifact, *endpoints[:3])
            q2_identity = endpoints[3]["identity"]
            treatment_delta = enumerate_raw_delta(endpoints[0]["_reader"], endpoints[3]["_reader"])
            treatment_hash = hashlib.sha256(_canonical_bytes(treatment_delta)).hexdigest()
            # Bind treatment to the frozen disk geometry, blessing identity, and exact p8.
            # Without this four-way comparison, a forbidden layout could reach a less precise
            # region classifier or escape when its bytes are outside the HFS+ ownership map.
            _same_layout(endpoints)
            phase = {"q2MtimeNs": q2_identity["mtimeNs"],
                     "freezeTimestampNs": artifact["frozenAtNs"],
                     "mtimeAfterFreeze": q2_identity["mtimeNs"] > artifact["frozenAtNs"],
                     "authority": ("sanity-only; agency and capture ordering require an external "
                                   "QEMU transcript and manifest")}
            if q2_identity["sha256"] == artifact["roles"]["source"]["contentSha256"]:
                result = {"verdict": "FAIL", "reason": "NO_CHANGE",
                          "complete": True, "treatmentDelta": treatment_delta,
                          "treatmentDeltaSha256": treatment_hash, "phase": phase}
            else:
                enforce_raw_caps(endpoints[0], artifact["controlDeltas"], treatment_delta)
                try:
                    admitted = admit_q2_nonvm(endpoints[0], endpoints[3],
                                              artifact["rawCalibration"])
                    semantic = verify_catalog_semantic_stability(
                        endpoints[0], endpoints[3], admitted)
                    ownership = classify_treatment_bytes(
                        endpoints[0], endpoints[3], treatment_delta, admitted)
                    relocation = verify_vm_relocation(endpoints[0], endpoints[3], admitted)
                except GateError as exc:
                    result = {"verdict": "FAIL", "reason": str(exc), "complete": True,
                              "treatmentDelta": treatment_delta,
                              "treatmentDeltaSha256": treatment_hash, "phase": phase}
                else:
                    if not RAW_PASS_ENABLED:
                        raise InconclusiveError(
                            "raw PASS disabled pending complete invariant review")
                    result = {"verdict": "PASS", "rawOwnershipComplete": True,
                              "transition": "same-CNID-shrink-relocation",
                              "ownership": ownership, "relocation": relocation,
                              "semanticStability": semantic,
                              "admittedNonVm": sorted(admitted["objects"]),
                              "treatmentDelta": treatment_delta,
                              "treatmentDeltaSha256": treatment_hash, "phase": phase,
                              "scope": ("final-state delta proves what changed; agency/order "
                                        "require external transcript and frame evidence")}
        for endpoint in endpoints:
            reader = endpoint.get("_reader")
            if reader is not None:
                reader.close()  # close-time identity failure is caught and cannot publish PASS
                endpoint["_reader"] = None
    except GateError as exc:
        json.dump({"verdict": "REJECT", "reason": str(exc)}, sys.stdout, sort_keys=True)
        sys.stdout.write("\n")
        return EXIT_REJECT
    except InconclusiveError as exc:
        json.dump({"verdict": "INCONCLUSIVE", "reason": str(exc)}, sys.stdout,
                  sort_keys=True)
        sys.stdout.write("\n")
        return EXIT_INCONCLUSIVE
    except Exception as exc:  # malformed input must never produce a pass
        json.dump({"verdict": "INPUT_ERROR", "reason": str(exc)}, sys.stdout, sort_keys=True)
        sys.stdout.write("\n")
        return EXIT_INPUT
    finally:
        for endpoint in endpoints:
            reader = endpoint.get("_reader")
            if reader is not None:
                try:
                    reader.close()
                except GateError:
                    pass  # an earlier parse/adjudication exception already forces non-PASS
    json.dump(result, sys.stdout, indent=2, sort_keys=True)
    sys.stdout.write("\n")
    return EXIT_FAIL if result.get("verdict") == "FAIL" else 0


if __name__ == "__main__":
    raise SystemExit(main())
