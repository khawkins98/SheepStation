"""Read-only evidence for an in-guest OS 9.3 install on a stopped private 9.2.2 target."""
from __future__ import annotations

from contextlib import closing
import hashlib
import json
from pathlib import Path

import ns_hfs_disk_receipt as hfs

OS_PACKAGE = "org.sheepstation.os"
APP_PACKAGE = "org.sheepstation.sheepbatchimage"
INSTALL_RECORD = "/System Folder/Preferences/SheepStation OS Receipt"
PREINSTALLED_GUEST_TOOLS = (
    ("/System Folder/Extensions/SheepStation Pointer", "INIT", "NSGT"),
    ("/System Folder/Extensions/SheepStation Hibernate", "INIT", "NSGT"),
    ("/System Folder/Extensions/SheepStation Webcam", "INIT", "NSGT"),
    ("/System Folder/Control Panels/SheepStation Settings", "APPL", "NSGT"),
    ("/Applications (Mac OS 9)/SheepStation Dock", "APPL", "NSGT"),
)


def _file(entries: dict, path: str) -> dict:
    # A slash can be part of a classic Mac filename. Check the actual parent chain
    # so a single name containing slashes cannot stand in for the required folders.
    parent = 2  # HFS+ root directory CNID
    for part in path.removeprefix("/").split("/"):
        item = entries.get((parent, part))
        if not item:
            raise ValueError(f"missing installed file {path!r}")
        parent = item["cnid"]
    if item["type"] != "file" or item["path"] != path:
        raise ValueError(f"expected a file at {path!r}")
    return item


def _verify_payload(volume: hfs.Volume, item: dict, expected: dict) -> dict:
    path = item["path"]
    # HFSPlusCatalogFile.userInfo starts 48 bytes after the padded catalog key.
    # Finder may update flags and icon positions when the user opens a folder.
    raw = item["recordSpan"].raw
    key_len = hfs.be16(raw, 0)
    info = 2 + key_len + (key_len & 1) + 48
    result = {"install_path": path, "cnid": item["cnid"]}
    for field in ("file_type", "creator"):
        code = raw[info:info + 4].decode("mac_roman")
        if code != expected["finder_metadata"][field]:
            raise ValueError(f"{path}: unexpected {field} {code!r}")
        result[field] = code
        info += 4

    for kind in ("data", "resource"):
        fork = item[kind + "Fork"]
        size_key = f"{kind}_fork_bytes"
        hash_key = f"{kind}_fork_sha256"
        if fork["size"] != expected[size_key]:
            raise ValueError(f"{path}: unexpected {kind} fork length {fork['size']}")
        if fork["extentCoverage"] != "full":
            raise ValueError(f"{path}: {kind} fork requires extents-overflow records")
        body = volume.read_fork(
            hfs.Fork(fork["size"], fork["totalBlocks"], [hfs.Extent(*e) for e in fork["extents"]]),
            f"{path} {kind} fork",
        )
        digest = hashlib.sha256(body).hexdigest()
        if digest != expected[hash_key]:
            raise ValueError(f"{path}: {kind} fork SHA-256 mismatch ({digest})")
        result[size_key] = len(body)
        result[hash_key] = digest
    return result


def expected_os_receipt_bytes(*, include_app: bool = True, gt_preinstalled: bool = False) -> bytes:
    return (
        f"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP={1 if include_app else 0}\r"
        f"GT_PREINSTALLED={1 if gt_preinstalled else 0}\r"
    ).encode("ascii")


def verify_install(
    disk: Path,
    catalog: Path,
    *,
    include_app: bool = True,
    gt_preinstalled: bool = False,
) -> dict:
    """Compare the guest's files to the build catalog. Boot and shutdown need separate evidence."""
    raw = catalog.read_bytes()
    disc = json.loads(raw)
    if disc["schema"] != "sheepstation-upgrade-disc/1" or disc["target_os_version"] != "9.3":
        raise ValueError("expected an OS 9.3 Upgrade Disc catalog")
    selected = (OS_PACKAGE, APP_PACKAGE) if include_app else (OS_PACKAGE,)
    with closing(hfs.Reader(disk)) as reader:
        part, volume, rejected = hfs.select_volume(reader, hfs.parse_apm(reader))
        if rejected:
            raise ValueError("expected exactly one Apple_HFS partition on the target")
        header = reader.read(volume.vh_sector * hfs.SECTOR, 8, "HFS+ volume header")
        if header[:4] != b"H+\x00\x04" or not hfs.be32(header, 4) & 0x100:
            raise ValueError("expected a cleanly unmounted HFS+ target")
        entries = {(i["parentCNID"], i["name"]): i for i in volume.catalog_inventory()}
        system_files = {}
        for name in ("System", "Finder", "Mac OS ROM"):
            path = "/System Folder/" + name
            item = _file(entries, path)
            if not (item["dataFork"]["size"] or item["resourceFork"]["size"]):
                raise ValueError(f"empty system file {path!r}")
            system_files[path] = item["cnid"]

        packages = {}
        seen = set()
        for package_id in selected:
            matches = [p for p in disc["packages"] if p["package_id"] == package_id]
            if len(matches) != 1 or not matches[0]["payloads"]:
                raise ValueError(f"expected one nonempty package {package_id}")
            packages[package_id] = []
            for payload in matches[0]["payloads"]:
                path = payload["install_path"]
                if path in seen:
                    raise ValueError(f"duplicate install path {path!r}")
                seen.add(path)
                packages[package_id].append(_verify_payload(volume, _file(entries, path), payload))
        # The companion writes this only after the selected payloads finish.
        # Bind it to this verification's selection; a record alone cannot prove
        # the payloads are complete, so they must also pass the checks above.
        guest_tools = {}
        if gt_preinstalled:
            for gt_path, expected_type, expected_creator in PREINSTALLED_GUEST_TOOLS:
                gt_item = _file(entries, gt_path)
                raw = gt_item["recordSpan"].raw
                key_len = hfs.be16(raw, 0)
                info = 2 + key_len + (key_len & 1) + 48
                file_type = raw[info:info + 4].decode("mac_roman")
                creator = raw[info + 4:info + 8].decode("mac_roman")
                if file_type != expected_type:
                    raise ValueError(f"{gt_path}: unexpected file_type {file_type!r}")
                if creator != expected_creator:
                    raise ValueError(f"{gt_path}: unexpected creator {creator!r}")
                if not (gt_item["dataFork"]["size"] or gt_item["resourceFork"]["size"]):
                    raise ValueError(f"empty pre-installed Guest Tool {gt_path!r}")
                guest_tools[gt_path] = {
                    "cnid": gt_item["cnid"],
                    "file_type": file_type,
                    "creator": creator,
                    "data_fork_bytes": gt_item["dataFork"]["size"],
                    "resource_fork_bytes": gt_item["resourceFork"]["size"],
                }
        record_data = expected_os_receipt_bytes(
            include_app=include_app,
            gt_preinstalled=gt_preinstalled,
        )
        install_record = _verify_payload(volume, _file(entries, INSTALL_RECORD), {
            "finder_metadata": {"file_type": "TEXT", "creator": "SSOS"},
            "data_fork_bytes": len(record_data),
            "data_fork_sha256": hashlib.sha256(record_data).hexdigest(),
            "resource_fork_bytes": 0,
            "resource_fork_sha256": hashlib.sha256(b"").hexdigest(),
        })
        return {
            "catalog_sha256": hashlib.sha256(raw).hexdigest(),
            "partition": part["index"],
            "clean_unmount": True,
            "system_files": system_files,
            "packages": packages,
            "guest_tools": guest_tools,
            "install_record": install_record,
        }
