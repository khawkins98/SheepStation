#!/usr/bin/env python3
"""Extract one exact classic resource from a stopped raw HFS+ image.

This is deliberately a read-only, fail-closed forensic helper.  It validates
the complete catalog through the VM-Off raw endpoint producer, accepts only a
fully primary-extented resource fork, and creates both outputs exclusively.
It never mounts the image and never opens it with write access.
"""

import argparse
import fcntl
import hashlib
import json
import os
import secrets
import stat
import struct
import sys
import tempfile
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "core", _TOOLS / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import ns_hfs_disk_receipt as disk
import ns_hfs_vm_off_delta as raw_endpoint


SCHEMA = "newsheep-hfsplus-resource-extract-v1"
EXIT_REJECT = 5


class ExtractError(ValueError):
    pass


def _span(start, length, limit, what):
    try:
        return disk.checked_span(start, length, limit, what)
    except disk.ReceiptError as exc:
        raise ExtractError(str(exc)) from exc


def parse_resource_fork(fork, wanted_type, wanted_id):
    """Return one exact resource and authenticated structural facts."""
    if len(fork) < 16:
        raise ExtractError("resource fork header is truncated")
    data_at, map_at, data_size, map_size = struct.unpack_from(">IIII", fork, 0)
    data_start, data_end = _span(data_at, data_size, len(fork), "resource data area")
    map_start, map_end = _span(map_at, map_size, len(fork), "resource map")
    if data_start < 16 or map_start < 16 or max(data_start, map_start) < min(data_end, map_end):
        raise ExtractError("resource data and map areas overlap or cover the header")
    if map_size < 28:
        raise ExtractError("resource map header is truncated")
    if fork[map_at:map_at + 16] != fork[:16]:
        raise ExtractError("resource map header copy disagrees with fork header")
    type_rel, name_rel = struct.unpack_from(">HH", fork, map_at + 24)
    type_at = map_at + type_rel
    name_at = map_at + name_rel
    _span(type_at, 2, map_end, "resource type list")
    if not (map_at + 28 <= type_at < map_end and map_start <= name_at <= map_end):
        raise ExtractError("resource map offsets leave the map")
    type_count = struct.unpack_from(">H", fork, type_at)[0] + 1
    if type_count > (map_end - type_at - 2) // 8:
        raise ExtractError("resource type list is truncated")

    seen_types = set()
    matches = []
    total_references = 0
    reference_spans = []
    data_spans = []
    type_entries_end = type_at + 2 + type_count * 8
    if name_at < type_entries_end:
        raise ExtractError("resource name list overlaps the type list")
    for type_index in range(type_count):
        entry = type_at + 2 + type_index * 8
        resource_type = fork[entry:entry + 4]
        count_minus_one, refs_rel = struct.unpack_from(">HH", fork, entry + 4)
        if resource_type in seen_types:
            raise ExtractError(f"duplicate resource type {resource_type.hex()}")
        seen_types.add(resource_type)
        reference_count = count_minus_one + 1
        refs_at = type_at + refs_rel
        _start, refs_end = _span(
            refs_at, reference_count * 12, map_end, "resource reference list")
        if refs_at < type_entries_end or refs_end > name_at:
            raise ExtractError("resource reference list overlaps the type list")
        if any(refs_at < prior_end and prior_start < refs_end
               for prior_start, prior_end in reference_spans):
            raise ExtractError("resource reference lists overlap")
        reference_spans.append((refs_at, refs_end))
        total_references += reference_count
        if total_references > 65536:
            raise ExtractError("resource map has too many references")
        seen_ids = set()
        for ref_index in range(reference_count):
            ref = refs_at + ref_index * 12
            resource_id, name_offset = struct.unpack_from(">hh", fork, ref)
            if resource_id in seen_ids:
                raise ExtractError(
                    f"duplicate resource id {resource_id} for type {resource_type.hex()}")
            seen_ids.add(resource_id)
            attrs_and_offset = struct.unpack_from(">I", fork, ref + 4)[0]
            attributes = attrs_and_offset >> 24
            relative_data = attrs_and_offset & 0x00FFFFFF
            payload_length_at = data_at + relative_data
            _span(payload_length_at, 4, data_end, "resource data length")
            payload_size = struct.unpack_from(">I", fork, payload_length_at)[0]
            payload_at, payload_end = _span(
                payload_length_at + 4, payload_size, data_end, "resource payload")
            record_span = (payload_length_at, payload_end)
            if any(record_span[0] < prior_end and prior_start < record_span[1]
                   for prior_start, prior_end in data_spans):
                raise ExtractError("resource data records overlap")
            data_spans.append(record_span)
            name = None
            if name_offset != -1:
                if name_offset < 0:
                    raise ExtractError("invalid negative resource name offset")
                name_record = name_at + name_offset
                _span(name_record, 1, map_end, "resource name length")
                name_size = fork[name_record]
                _span(name_record + 1, name_size, map_end, "resource name")
                name = fork[name_record + 1:name_record + 1 + name_size].decode(
                    "mac_roman", "strict")
            if resource_type == wanted_type and resource_id == wanted_id:
                matches.append({
                    "payload": fork[payload_at:payload_end],
                    "typeIndex": type_index,
                    "referenceIndex": ref_index,
                    "attributes": attributes,
                    "name": name,
                    "dataOffset": relative_data,
                })
    if not matches:
        raise ExtractError(
            f"resource type={wanted_type.hex()} id={wanted_id} is missing")
    if len(matches) != 1:
        raise ExtractError("resource selection is ambiguous")
    selected = matches[0]
    selected["map"] = {
        "dataOffset": data_at, "dataLength": data_size,
        "mapOffset": map_at, "mapLength": map_size,
        "typeCount": type_count, "referenceCount": total_references,
    }
    return selected


def _parse_type(text):
    try:
        value = text.encode("mac_roman", "strict")
    except UnicodeEncodeError as exc:
        raise ExtractError("resource type is not MacRoman") from exc
    if len(value) != 4:
        raise ExtractError("resource type must encode to exactly four MacRoman bytes")
    return value


def _open_trusted_parent(output, receipt_output):
    if output.parent != receipt_output.parent:
        raise ExtractError("payload and receipt must use the same parent directory")
    parent = output.parent
    flags = os.O_RDONLY | getattr(os, "O_DIRECTORY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(parent, flags)
    try:
        facts = os.fstat(fd)
        pathname = os.stat(parent, follow_symlinks=False)
    except Exception:
        os.close(fd)
        raise
    mode = stat.S_IMODE(facts.st_mode)
    if (not stat.S_ISDIR(facts.st_mode) or
            (facts.st_dev, facts.st_ino) != (pathname.st_dev, pathname.st_ino)):
        os.close(fd)
        raise ExtractError("output parent pathname is not the opened real directory")
    if facts.st_uid != os.geteuid():
        os.close(fd)
        raise ExtractError("output parent is not owned by the effective user")
    if mode & 0o022:
        os.close(fd)
        raise ExtractError("output parent is group- or world-writable")
    return fd, {
        "path": str(parent.resolve()), "dev": facts.st_dev, "ino": facts.st_ino,
        "uid": facts.st_uid, "mode": f"{mode:04o}", "sameParent": True,
        "ownedByEffectiveUser": True, "groupWorldWritable": False,
        "openedWith": "O_DIRECTORY|O_NOFOLLOW", "verified": True,
    }


def _make_private_stage(parent_fd, parent):
    created_path = Path(tempfile.mkdtemp(
        prefix=f".extract-hfsplus-resource-{secrets.token_hex(8)}-", dir=parent))
    name = created_path.name
    created = os.stat(name, dir_fd=parent_fd, follow_symlinks=False)
    flags = os.O_RDONLY | getattr(os, "O_DIRECTORY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = None
    try:
        fd = os.open(name, flags, dir_fd=parent_fd)
        facts = os.fstat(fd)
        pathname = os.stat(name, dir_fd=parent_fd, follow_symlinks=False)
        if (not stat.S_ISDIR(facts.st_mode) or stat.S_IMODE(facts.st_mode) != 0o700 or
                facts.st_uid != os.geteuid() or
                (facts.st_dev, facts.st_ino) != (created.st_dev, created.st_ino) or
                (facts.st_dev, facts.st_ino) != (pathname.st_dev, pathname.st_ino)):
            raise ExtractError("private staging directory identity or policy is invalid")
        return name, fd
    except Exception:
        if fd is not None:
            os.close(fd)
        try:
            current = os.stat(name, dir_fd=parent_fd, follow_symlinks=False)
            if ((current.st_dev, current.st_ino) == (created.st_dev, created.st_ino) and
                    stat.S_ISDIR(current.st_mode)):
                os.rmdir(name, dir_fd=parent_fd)
        except OSError:
            pass
        raise


def _reserve_staged_file(stage_fd, label):
    name = f"{label}-{secrets.token_hex(16)}.tmp"
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(name, flags, 0o600, dir_fd=stage_fd)
    facts = os.fstat(fd)
    if not stat.S_ISREG(facts.st_mode) or stat.S_IMODE(facts.st_mode) != 0o600:
        os.close(fd)
        try:
            current = os.stat(name, dir_fd=stage_fd, follow_symlinks=False)
            if (current.st_dev, current.st_ino) == (facts.st_dev, facts.st_ino):
                os.unlink(name, dir_fd=stage_fd)
        except OSError:
            pass
        raise ExtractError("private staged output identity or mode is invalid")
    return {"name": name, "fd": fd, "dev": facts.st_dev, "ino": facts.st_ino}


def _verify_staged_source(stage_fd, item):
    found = os.stat(item["name"], dir_fd=stage_fd, follow_symlinks=False)
    if (not stat.S_ISREG(found.st_mode) or
            (found.st_dev, found.st_ino) != (item["dev"], item["ino"])):
        raise ExtractError("staged output pathname was substituted before publication")


def _unlink_staged_owned(stage_fd, item):
    try:
        _verify_staged_source(stage_fd, item)
    except (FileNotFoundError, ExtractError):
        return
    os.unlink(item["name"], dir_fd=stage_fd)


def _write_bytes(stream, content):
    stream.write(content)


def _fsync_file(fd):
    os.fsync(fd)


def _publish_no_replace(stage_fd, staged_name, parent_fd, final_name):
    os.link(staged_name, final_name, src_dir_fd=stage_fd, dst_dir_fd=parent_fd,
            follow_symlinks=False)


def _publish_outputs(output, receipt_output, payload, result):
    """Publish receipt last; its existence is the only completion authority."""
    parent_fd, parent_facts = _open_trusted_parent(output, receipt_output)
    stage_name = stage_fd = None
    items = []
    try:
        stage_name, stage_fd = _make_private_stage(parent_fd, output.parent)
        items.append(_reserve_staged_file(stage_fd, "payload"))
        items.append(_reserve_staged_file(stage_fd, "receipt"))
        payload_item, receipt_item = items
        result["outputs"]["trustedParent"] = parent_facts
        receipt_bytes = (json.dumps(result, indent=2, sort_keys=True) + "\n").encode()
        for item, content in zip(items, (payload, receipt_bytes)):
            fd = item["fd"]
            with os.fdopen(fd, "wb", closefd=True) as stream:
                item["fd"] = None
                _write_bytes(stream, content)
                stream.flush()
                _fsync_file(stream.fileno())
        # Hard-link publication is atomic and refuses an existing destination;
        # unlike rename(), it cannot silently overwrite an unrelated artifact.
        _verify_staged_source(stage_fd, payload_item)
        _publish_no_replace(stage_fd, payload_item["name"], parent_fd, output.name)
        os.fsync(parent_fd)
        _verify_staged_source(stage_fd, receipt_item)
        _publish_no_replace(stage_fd, receipt_item["name"], parent_fd,
                            receipt_output.name)
        os.fsync(parent_fd)
        for item in items:
            _unlink_staged_owned(stage_fd, item)
        os.fsync(stage_fd)
        os.rmdir(stage_name, dir_fd=parent_fd)
        stage_name = None
        os.fsync(parent_fd)
    except Exception:
        # Never delete a final pathname: after atomic publication it is no
        # longer private staging. A payload without a receipt is explicitly
        # incomplete, and the receipt remains the sole completion authority.
        for item in items:
            if item["fd"] is not None:
                try:
                    os.close(item["fd"])
                except OSError:
                    pass
                item["fd"] = None
            if stage_fd is not None:
                _unlink_staged_owned(stage_fd, item)
        if stage_fd is not None:
            try:
                os.fsync(stage_fd)
            except OSError:
                pass
        if stage_name is not None:
            try:
                os.rmdir(stage_name, dir_fd=parent_fd)
                stage_name = None
            except OSError:
                # Unknown/substituted entries are never guessed safe to remove.
                pass
        raise
    finally:
        if stage_fd is not None:
            os.close(stage_fd)
        os.close(parent_fd)


def extract(image, catalog_path, resource_type, resource_id, output, receipt_output):
    image = Path(image)
    output, receipt_output = Path(output), Path(receipt_output)
    if output == receipt_output:
        raise ExtractError("payload and receipt outputs must be different paths")
    if not catalog_path.startswith("/") or catalog_path == "/" or "//" in catalog_path:
        raise ExtractError("catalog path must be one exact absolute file path")
    if not -32768 <= resource_id <= 32767:
        raise ExtractError("resource id is outside signed 16-bit range")
    wanted_type = _parse_type(resource_type)

    endpoint = raw_endpoint.produce_raw_endpoint(image)
    reader = endpoint["_reader"]
    try:
        access_mode = fcntl.fcntl(reader.fd, fcntl.F_GETFL) & os.O_ACCMODE
        if access_mode != os.O_RDONLY:
            raise ExtractError("raw image descriptor is not O_RDONLY")
        matches = [item for item in endpoint["catalogInventory"]
                   if item["type"] == "file" and item["path"] == catalog_path]
        if len(matches) != 1:
            raise ExtractError(
                f"exact catalog path {catalog_path!r} has {len(matches)} file matches")
        item = matches[0]
        fork_fact = item["resourceFork"]
        if fork_fact["size"] <= 0:
            raise ExtractError("selected file has an empty resource fork")
        if (fork_fact["extentCoverage"] != "full" or
                fork_fact["primaryExtentBlocks"] != fork_fact["totalBlocks"]):
            raise ExtractError("resource fork is not fully covered by primary extents")
        raw_item = next(x for x in endpoint["_catalogRawInventory"]
                        if x["cnid"] == item["cnid"])
        parsed_fork = disk.Fork(
            fork_fact["size"], fork_fact["totalBlocks"],
            [disk.Extent(start, count) for start, count in fork_fact["extents"]])
        fork_bytes = endpoint["_volume"].read_fork(parsed_fork, "selected resource fork")
        selected = parse_resource_fork(fork_bytes, wanted_type, resource_id)
        payload = selected.pop("payload")
        identity_after = reader.identity()
        identity_before = endpoint["identity"]
        if identity_after != identity_before:
            raise ExtractError("raw image identity changed before output creation")
        physical_spans = endpoint["_volume"].fork_physical_spans(
            parsed_fork, 0, parsed_fork.logical_size, "selected resource fork")
        result = {
            "schema": SCHEMA,
            "verdict": "PASS",
            "readOnly": {"mountUsedByTool": False, "operation": "raw-pread",
                         "openMode": "O_RDONLY", "verified": True},
            "source": {"identityBefore": identity_before,
                       "identityAfter": identity_after,
                       "closeVerified": False,
                       "cleanUnmounted": endpoint["cleanUnmounted"],
                       "selectedPartition": endpoint["layout"]["mainIndex"],
                       "selectedVolume": endpoint["layout"]["mainName"],
                       "geometry": {
                           "base": endpoint["layout"]["base"],
                           "hfsEnd": endpoint["layout"]["hfsEnd"],
                           "blockSize": endpoint["layout"]["blockSize"],
                           "totalBlocks": endpoint["layout"]["totalBlocks"],
                       },
                       "blessing": endpoint["layout"]["blessing"]},
            "file": {"path": catalog_path, "cnid": item["cnid"],
                     "parentCNID": item["parentCNID"],
                     "catalogRecordPhysicalSpans": raw_item["recordPhysicalSpans"],
                     "resourceFork": fork_fact,
                     "resourceForkPhysicalSpans": physical_spans,
                     "resourceForkSha256": hashlib.sha256(fork_bytes).hexdigest()},
            "resource": {"type": resource_type,
                         "typeHex": wanted_type.hex(), "id": resource_id,
                         "name": selected["name"], "attributes": selected["attributes"],
                         "dataOffset": selected["dataOffset"],
                         "typeIndex": selected["typeIndex"],
                         "referenceIndex": selected["referenceIndex"],
                         "size": len(payload), "sha256": hashlib.sha256(payload).hexdigest(),
                         "map": selected["map"]},
            "outputs": {"payload": str(output.resolve()),
                        "receipt": str(receipt_output.resolve()),
                        "completionAuthority": "receipt-published-last"},
        }
        # RawImage.close repeats the descriptor identity check.  Finish that
        # authentication before creating either output; otherwise a concurrent
        # source mutation could leave apparently successful artifacts behind.
        reader.close()
        result["source"]["closeVerified"] = True
        _publish_outputs(output, receipt_output, payload, result)
        return result
    finally:
        reader.close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--path", required=True, dest="catalog_path")
    parser.add_argument("--type", required=True, dest="resource_type")
    parser.add_argument("--id", required=True, type=int, dest="resource_id")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--receipt", required=True, type=Path, dest="receipt_output")
    args = parser.parse_args(argv)
    try:
        result = extract(**vars(args))
    except (ExtractError, raw_endpoint.GateError, disk.ReceiptError, OSError) as exc:
        print(json.dumps({"schema": SCHEMA, "verdict": "REJECT", "reason": str(exc)},
                         sort_keys=True), file=sys.stderr)
        return EXIT_REJECT
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
