#!/usr/bin/env python3
"""Offline, read-only HFS+ disk-mutation receipt decoder.

This tool reports disk structure and byte changes.  It deliberately has no
acceptance, provider, or File-Mapping verdict vocabulary: those are runtime
claims and cannot be derived from an offline disk diff.
"""

import argparse
import bisect
import copy
import json
import os
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

SECTOR = 512
MAX_U64 = (1 << 64) - 1
DEFAULT_MAX_CHANGED_SECTORS = 100_000


class ReceiptError(ValueError):
    pass


def checked_span(start, count, limit, what):
    if not isinstance(start, int) or not isinstance(count, int) or start < 0 or count < 0:
        raise ReceiptError(f"invalid {what} range")
    end = start + count
    if end > MAX_U64 or end < start or end > limit:
        raise ReceiptError(f"{what} range outside image")
    return start, end


class Reader:
    def __init__(self, path):
        self.path = Path(path)
        self.size = self.path.stat().st_size
        self.fp = self.path.open("rb")

    def close(self):
        self.fp.close()

    def read(self, offset, length, what="data"):
        checked_span(offset, length, self.size, what)
        self.fp.seek(offset)
        data = self.fp.read(length)
        if len(data) != length:
            raise ReceiptError(f"truncated {what}")
        return data


def be16(buf, off):
    return struct.unpack_from(">H", buf, off)[0]


def be32(buf, off):
    return struct.unpack_from(">I", buf, off)[0]


def be64(buf, off):
    return struct.unpack_from(">Q", buf, off)[0]


def cstr(buf):
    return buf.split(b"\0", 1)[0].decode("mac_roman", "replace")


@dataclass(frozen=True)
class Extent:
    start: int
    count: int


@dataclass
class Fork:
    logical_size: int
    total_blocks: int
    extents: list


@dataclass(frozen=True)
class BTreeRecordSpan:
    node_number: int
    node_kind: int
    record_index: int
    local_start: int
    local_end: int
    fork_logical_start: int
    fork_logical_end: int
    raw: bytes


@dataclass(frozen=True)
class BTreeStructuralSpan:
    node_number: int
    role: str
    local_start: int
    local_end: int
    fork_logical_start: int
    fork_logical_end: int
    raw: bytes


def parse_fork(buf, off):
    logical, total = be64(buf, off), be32(buf, off + 12)
    extents = []
    for i in range(8):
        start, count = struct.unpack_from(">II", buf, off + 16 + i * 8)
        if count:
            extents.append(Extent(start, count))
        elif start:
            raise ReceiptError("zero-length fork extent has a nonzero start")
    if sum(x.count for x in extents) > total:
        raise ReceiptError("fork extents exceed totalBlocks")
    return Fork(logical, total, extents)


class Volume:
    def __init__(self, reader, part_start, part_count):
        self.r = reader
        self.part_start = part_start
        self.part_count = part_count
        self.part_byte = part_start * SECTOR
        self.part_bytes = part_count * SECTOR
        mdb = reader.read(self.part_byte + 2 * SECTOR, SECTOR, "wrapper MDB")
        self.wrapper = be16(mdb, 0) == 0x4244
        if self.wrapper:
            if be16(mdb, 124) != 0x482B:
                raise ReceiptError("HFS wrapper has no embedded HFS+ volume")
            alloc_size, alloc_start = be32(mdb, 20), be16(mdb, 28)
            embed_start, embed_count = be16(mdb, 126), be16(mdb, 128)
            if not alloc_size or alloc_size % SECTOR:
                raise ReceiptError("invalid wrapper allocation block size")
            self.base = self.part_byte + alloc_start * SECTOR + embed_start * alloc_size
            self.wrapper_mdb_sector = part_start + 2
            embedded_bytes = embed_count * alloc_size
            _, self.volume_end = checked_span(
                self.base, embedded_bytes, self.part_byte + self.part_bytes,
                "embedded HFS+ volume")
        else:
            self.base = self.part_byte
            self.wrapper_mdb_sector = None
            self.volume_end = self.part_byte + self.part_bytes
        vh = reader.read(self.base + 2 * SECTOR, SECTOR, "HFS+ volume header")
        if be16(vh, 0) not in (0x482B, 0x4858) or be16(vh, 2) < 4:
            raise ReceiptError("invalid HFS+ volume header")
        self.block_size = be32(vh, 40)
        self.total_blocks = be32(vh, 44)
        if (self.block_size < SECTOR or self.block_size % SECTOR or
                self.block_size & (self.block_size - 1)):
            raise ReceiptError("invalid HFS+ allocation block size")
        _, hfs_end = checked_span(self.base, self.total_blocks * self.block_size,
                                  self.volume_end, "HFS+ allocation blocks")
        self.hfs_end = hfs_end
        self.annex_bytes = self.volume_end - hfs_end
        self.counters = {
            "fileCount": be32(vh, 32), "folderCount": be32(vh, 36),
            "freeBlocks": be32(vh, 48), "nextAllocation": be32(vh, 52),
            "nextCatalogID": be32(vh, 64), "writeCount": be32(vh, 68),
        }
        self.allocation = parse_fork(vh, 112)
        self.extents = parse_fork(vh, 192)
        self.catalog = parse_fork(vh, 272)
        self.vh_sector = self.base // SECTOR + 2
        self.alt_vh_sector = self.hfs_end // SECTOR - 2
        self.alt_wrapper_mdb_sector = part_start + part_count - 2 if self.wrapper else None
        self._validate_fork(self.allocation, "allocation bitmap")
        self._validate_fork(self.extents, "extents overflow")
        self._validate_fork(self.catalog, "catalog")
        self._catalog_inventory_cache = None

    def _validate_fork(self, fork, what):
        if not fork.logical_size or not fork.total_blocks:
            raise ReceiptError(f"empty required {what} fork")
        spans = []
        for extent in fork.extents:
            spans.append(checked_span(extent.start, extent.count, self.total_blocks, what))
        for previous, current in zip(sorted(spans), sorted(spans)[1:]):
            if current[0] < previous[1]:
                raise ReceiptError(f"overlapping {what} extents")
        if fork.logical_size > fork.total_blocks * self.block_size:
            raise ReceiptError(f"{what} logical size exceeds totalBlocks")
        if sum(x.count for x in fork.extents) != fork.total_blocks:
            raise ReceiptError(f"{what} primary extents are incomplete (unsupported)")

    def _validate_file_fork(self, fork, what):
        spans = [checked_span(x.start, x.count, self.total_blocks, what) for x in fork.extents]
        for previous, current in zip(sorted(spans), sorted(spans)[1:]):
            if current[0] < previous[1]:
                raise ReceiptError(f"overlapping {what} extents")
        if fork.logical_size > fork.total_blocks * self.block_size:
            raise ReceiptError(f"{what} logical size exceeds totalBlocks")

    def read_fork(self, fork, what):
        remain = fork.logical_size
        out = bytearray()
        for extent in fork.extents:
            n = min(remain, extent.count * self.block_size)
            out += self.r.read(self.base + extent.start * self.block_size, n, what)
            remain -= n
            if not remain:
                break
        if remain:
            raise ReceiptError(f"{what} needs extents-overflow records")
        return bytes(out)

    def sector_ranges(self, fork):
        result = []
        per = self.block_size // SECTOR
        for extent in fork.extents:
            first = self.base // SECTOR + extent.start * per
            result.append((first, first + extent.count * per))
        return result

    def fork_physical_spans(self, fork, logical_start, logical_end, what):
        """Map a fork-logical byte range through primary extents without inventing contiguity."""
        if sum(x.count for x in fork.extents) != fork.total_blocks:
            raise ReceiptError(f"{what} primary extents are incomplete (unsupported)")
        for extent in fork.extents:
            checked_span(extent.start, extent.count, self.total_blocks, what)
        if not (isinstance(logical_start, int) and isinstance(logical_end, int) and
                0 <= logical_start <= logical_end <= fork.logical_size):
            raise ReceiptError(f"invalid {what} fork-logical span")
        remain, skip, spans = logical_end - logical_start, logical_start, []
        for extent in fork.extents:
            extent_bytes = extent.count * self.block_size
            if skip >= extent_bytes:
                skip -= extent_bytes
                continue
            take = min(remain, extent_bytes - skip)
            spans.append({"start": self.base + extent.start * self.block_size + skip,
                          "end": self.base + extent.start * self.block_size + skip + take})
            remain -= take
            skip = 0
            if not remain:
                break
        if remain:
            raise ReceiptError(f"{what} span needs extents-overflow records")
        return spans

    def catalog_named(self, wanted):
        """Return the legacy named-file fact after stricter full-catalog validation."""
        matches = []
        for item in self.catalog_inventory():
            if item["type"] != "file" or item["name"] != wanted:
                continue
            fork = item["dataFork"]
            matches.append({"cnid": item["cnid"], "size": fork["size"],
                            "totalBlocks": fork["totalBlocks"],
                            "extents": fork["extents"],
                            "extent_coverage": fork["extentCoverage"],
                            "primary_extent_blocks": fork["primaryExtentBlocks"]})
        if len(matches) > 1:
            raise ReceiptError(f"ambiguous catalog name {wanted!r}")
        return matches[0] if matches else None

    def catalog_inventory(self):
        if self._catalog_inventory_cache is not None:
            return copy.deepcopy(list(self._catalog_inventory_cache))
        detailed = btree_record_spans(self.read_fork(self.catalog, "catalog"), "catalog")
        items, cnids, names = [], {}, {}

        def fork_fact(value, off, label):
            parsed = parse_fork(value, off)
            self._validate_file_fork(parsed, label)
            primary = sum(x.count for x in parsed.extents)
            return {"size": parsed.logical_size, "totalBlocks": parsed.total_blocks,
                    "extents": [[x.start, x.count] for x in parsed.extents],
                    "extentCoverage": "full" if primary == parsed.total_blocks else "partial",
                    "primaryExtentBlocks": primary}

        for span in detailed["records"]:
            rec = span.raw
            if len(rec) < 10:
                raise ReceiptError("short catalog key")
            key_len, parent, chars = be16(rec, 0), be32(rec, 2), be16(rec, 6)
            if key_len < 6 or chars > (key_len - 6) // 2:
                raise ReceiptError("invalid catalog key")
            name = rec[8:8 + chars * 2].decode("utf-16-be", "strict")
            value_at = 2 + key_len + (key_len & 1)
            if value_at + 2 > len(rec):
                raise ReceiptError("truncated catalog record")
            record_type = be16(rec, value_at)
            if record_type not in (1, 2):
                continue
            minimum = 88 if record_type == 1 else 248
            if value_at + minimum > len(rec):
                raise ReceiptError("truncated catalog folder record" if record_type == 1
                                   else "truncated catalog file record")
            cnid = be32(rec, value_at + 8)
            if cnid in cnids:
                raise ReceiptError(f"duplicate catalog CNID {cnid}")
            name_key = (parent, name)
            if name_key in names:
                raise ReceiptError(f"duplicate catalog name {name!r} under parent {parent}")
            item = {"cnid": cnid, "parentCNID": parent, "name": name,
                    "type": "folder" if record_type == 1 else "file",
                    "dataFork": None, "resourceFork": None,
                    "recordSpan": span,
                    "recordPhysicalSpans": self.fork_physical_spans(
                        self.catalog, span.fork_logical_start, span.fork_logical_end,
                        "catalog record")}
            if record_type == 2:
                item["dataFork"] = fork_fact(rec, value_at + 88, f"{name} data fork")
                item["resourceFork"] = fork_fact(rec, value_at + 168, f"{name} resource fork")
            cnids[cnid], names[name_key] = item, item
            items.append(item)

        root = cnids.get(2)
        if root is None or root["type"] != "folder" or root["parentCNID"] != 1:
            raise ReceiptError("catalog root must be folder CNID 2 with parent CNID 1")

        def path_for(item):
            parts, seen, current = [item["name"]], set(), item["parentCNID"]
            if item["cnid"] == 2:
                return "/"
            if current in (0, 1):
                raise ReceiptError(f"non-root catalog CNID {item['cnid']} has invalid parent {current}")
            while current != 2:
                if current in seen:
                    raise ReceiptError(f"catalog parent cycle at CNID {current}")
                seen.add(current)
                parent = cnids.get(current)
                if parent is None or parent["type"] != "folder":
                    raise ReceiptError(f"catalog parent CNID {current} is absent or not a folder")
                parts.append(parent["name"])
                current = parent["parentCNID"]
            return "/" + "/".join(reversed(parts))

        for item in items:
            item["path"] = path_for(item)
        self._catalog_inventory_cache = tuple(items)
        return copy.deepcopy(list(self._catalog_inventory_cache))


def btree_record_spans(data, what):
    if len(data) < 512:
        raise ReceiptError(f"short {what} B-tree")
    # Header node descriptor is 14 bytes; record 0 is the 106-byte BTHeaderRec.
    node_size = be16(data, 14 + 18)
    if node_size < 256 or node_size > 32768 or node_size & (node_size - 1):
        raise ReceiptError(f"invalid {what} B-tree node size")
    if len(data) % node_size:
        raise ReceiptError(f"truncated {what} B-tree node")
    if struct.unpack_from(">b", data, 8)[0] != 1:
        raise ReceiptError(f"{what} B-tree does not start with a header node")
    header_count = be16(data, 10)
    if not header_count:
        raise ReceiptError(f"empty {what} B-tree header node")
    header_offsets = [be16(data, node_size - 2 * (i + 1)) for i in range(header_count + 1)]
    if header_offsets[0] != 14 or header_offsets[1] < 14 + 30:
        raise ReceiptError(f"invalid {what} B-tree header record")
    header = data[14:header_offsets[1]]
    root_node = be32(header, 2)
    first_leaf, last_leaf = be32(header, 10), be32(header, 14)
    total_nodes, declared_free = be32(header, 22), be32(header, 26)
    available_nodes = len(data) // node_size
    if not total_nodes or total_nodes > available_nodes:
        raise ReceiptError(f"invalid {what} B-tree totalNodes")

    def node_layout(node_number, required_kind=None):
        if node_number >= total_nodes or node_number >= available_nodes:
            raise ReceiptError(f"{what} B-tree node number outside fork")
        node = data[node_number * node_size:(node_number + 1) * node_size]
        kind, _height, count = struct.unpack_from(">bBH", node, 8)
        if count > (node_size - 14) // 2:
            raise ReceiptError(f"invalid {what} record count")
        offsets = [be16(node, node_size - 2 * (i + 1)) for i in range(count + 1)]
        if any(x < 14 or x > node_size for x in offsets):
            raise ReceiptError(f"invalid {what} record offset")
        table_start = node_size - 2 * (count + 1)
        if offsets[0] != 14 or offsets[-1] > table_start:
            raise ReceiptError(f"incomplete or overlapping {what} node layout")
        if any(offsets[i] >= offsets[i + 1] for i in range(count)):
            raise ReceiptError(f"overlapping {what} records")
        if kind not in (-1, 0, 1, 2):
            raise ReceiptError(f"invalid {what} B-tree node kind")
        if required_kind is not None and kind != required_kind:
            raise ReceiptError(f"unexpected {what} B-tree node kind")
        return node, kind, offsets

    # The header map record is followed by the record of each linked map node.  Reading just
    # enough layout to assemble that bitmap is unavoidable; no other node bytes are trusted
    # until the resulting allocation bit authenticates them.
    header_node_raw, header_kind, header_offsets = node_layout(0, 1)
    if header_kind != 1 or len(header_offsets) != 4:
        raise ReceiptError(f"{what} header node must contain exactly three records")
    if be32(header_node_raw, 4) != 0:
        raise ReceiptError(f"{what} B-tree header bLink must be zero")
    if (header_offsets[1] - header_offsets[0] != 106 or
            header_offsets[2] - header_offsets[1] != 128 or
            header_offsets[3] - header_offsets[2] != node_size - 256):
        raise ReceiptError(f"invalid {what} B-tree header record sizes")
    bitmap = bytearray(header_node_raw[header_offsets[2]:header_offsets[3]])
    map_capacity = node_size - 20
    required_bytes = (total_nodes + 7) // 8
    required_maps = max(0, (max(0, required_bytes - len(bitmap)) + map_capacity - 1) // map_capacity)
    map_nodes, seen_map, current_map = [], set(), be32(header_node_raw, 0)
    for _map_index in range(required_maps):
        if not current_map:
            raise ReceiptError(f"truncated {what} B-tree allocation bitmap")
        if current_map in seen_map:
            raise ReceiptError(f"{what} B-tree map-node chain cycle")
        seen_map.add(current_map)
        map_node, kind, offsets = node_layout(current_map, 2)
        # Apple TN1150, "Map Nodes": fLink is the continuation chain; bLink is unused and
        # must be zero for every map node. The header node's bLink must likewise be zero.
        if (len(offsets) != 2 or offsets[1] - offsets[0] != map_capacity or
                be32(map_node, 4) != 0):
            raise ReceiptError(f"invalid {what} B-tree map node")
        bitmap.extend(map_node[offsets[0]:offsets[1]])
        map_nodes.append(current_map)
        current_map = be32(map_node, 0)
    if current_map:
        raise ReceiptError(f"trailing {what} B-tree map node")
    if len(bitmap) * 8 < total_nodes:
        raise ReceiptError(f"truncated {what} B-tree allocation bitmap")
    # Fail closed on unused allocation bits. TN1150 defines the used-bit meaning but does not
    # assign semantics to capacity beyond totalNodes, so accepting nonzero tail data could
    # authenticate nodes outside the declared tree.
    if any(bitmap_bit for bit in range(total_nodes, len(bitmap) * 8)
           for bitmap_bit in [(bitmap[bit // 8] >> (7 - bit % 8)) & 1]):
        raise ReceiptError(f"nonzero unused tail bits in {what} B-tree allocation bitmap")

    def is_allocated(node_number):
        return bool((bitmap[node_number // 8] >> (7 - node_number % 8)) & 1)

    if not is_allocated(0):
        raise ReceiptError(f"{what} B-tree header node is marked free")
    if root_node and (root_node >= total_nodes or not is_allocated(root_node)):
        raise ReceiptError(f"{what} B-tree root node is marked free or outside tree")
    for node_number in map_nodes:
        if not is_allocated(node_number):
            raise ReceiptError(f"{what} B-tree map node is marked free")
    actual_free = sum(not is_allocated(n) for n in range(total_nodes))
    if actual_free != declared_free:
        raise ReceiptError(f"{what} B-tree freeNodes disagrees with allocation bitmap")

    structural, allocated, free_nodes = [], [], []

    def records_at(node_number, required_kind=None):
        node, kind, offsets = node_layout(node_number, required_kind)
        if kind == 1 and node_number != 0:
            raise ReceiptError(f"unexpected extra {what} B-tree header node")
        count = len(offsets) - 1
        spans = [BTreeRecordSpan(node_number, kind, i, offsets[i], offsets[i + 1],
                                 node_number * node_size + offsets[i],
                                 node_number * node_size + offsets[i + 1],
                                 bytes(node[offsets[i]:offsets[i + 1]]))
                 for i in range(count)]
        structural.append(BTreeStructuralSpan(
            node_number, "descriptor", 0, 14, node_number * node_size,
            node_number * node_size + 14, bytes(node[:14])))
        free_start = offsets[-1] if offsets else 14
        table_start = node_size - 2 * (count + 1)
        roles = ("header-record", "user-data-record", "map-record") if kind == 1 else ()
        if kind == 1 and len(spans) != 3:
            raise ReceiptError(f"{what} header node must contain exactly three records")
        for i, record in enumerate(spans):
            role = roles[i] if roles else "record"
            structural.append(BTreeStructuralSpan(
                node_number, role, record.local_start, record.local_end,
                record.fork_logical_start, record.fork_logical_end, record.raw))
        if free_start < table_start:
            structural.append(BTreeStructuralSpan(
                node_number, "free-space", free_start, table_start,
                node_number * node_size + free_start, node_number * node_size + table_start,
                bytes(node[free_start:table_start])))
        structural.append(BTreeStructuralSpan(
            node_number, "offset-table", table_start, node_size,
            node_number * node_size + table_start, (node_number + 1) * node_size,
            bytes(node[table_start:])))
        return node, spans

    # Retain the header node's descriptor/header/map/offset-table spans for callers that must
    # distinguish record mutation from B-tree structural churn. Leaf records remain the public
    # record sequence, preserving btree_records() behavior exactly.
    for node_number in range(total_nodes):
        if not is_allocated(node_number):
            start = node_number * node_size
            free_nodes.append(BTreeStructuralSpan(
                node_number, "unallocated-node", 0, node_size, start, start + node_size,
                bytes(data[start:start + node_size])))
            continue
        _node, spans = records_at(node_number, 1 if node_number == 0 else None)
        allocated.append({"nodeNumber": node_number,
                          "kind": struct.unpack_from(">b", data, node_number * node_size + 8)[0],
                          "records": spans})
    allocated_by_number = {x["nodeNumber"]: x for x in allocated}
    empty = root_node == first_leaf == last_leaf == 0
    if not empty and (not root_node or not first_leaf or not last_leaf):
        raise ReceiptError(f"inconsistent nonempty {what} B-tree topology")
    if root_node:
        root_kind = allocated_by_number[root_node]["kind"]
        if root_kind not in (-1, 0):
            raise ReceiptError(f"invalid {what} B-tree root node kind")
        if root_kind == -1 and (first_leaf != root_node or last_leaf != root_node):
            raise ReceiptError(f"leaf root disagrees with {what} leaf endpoints")
    if any(x["kind"] == 2 and x["nodeNumber"] not in seen_map for x in allocated):
        raise ReceiptError(f"unlinked {what} B-tree map node")
    out, seen, current = [], set(), first_leaf
    while current:
        if current in seen or len(seen) >= total_nodes:
            raise ReceiptError(f"{what} B-tree leaf chain cycle")
        if not is_allocated(current):
            raise ReceiptError(f"{what} live leaf node is marked free")
        seen.add(current)
        node = data[current * node_size:(current + 1) * node_size]
        kind = struct.unpack_from(">b", node, 8)[0]
        if kind != -1:
            raise ReceiptError(f"{what} leaf chain points to non-leaf node")
        records = allocated_by_number[current]["records"]
        out.extend(records)
        next_node = be32(node, 0)
        if not next_node and current != last_leaf:
            raise ReceiptError(f"{what} B-tree leaf chain ends before lastLeafNode")
        current = next_node
    if bool(first_leaf) != bool(last_leaf):
        raise ReceiptError(f"inconsistent {what} B-tree leaf endpoints")
    return {"nodeSize": node_size, "records": out, "structural": structural,
            "allocatedNodes": allocated, "freeNodes": free_nodes,
            "allocationBitmap": bytes(bitmap)}


def btree_records(data, what):
    """Backward-compatible raw-record projection of the detailed validated API."""
    return [span.raw for span in btree_record_spans(data, what)["records"]]


def parse_apm(reader):
    block0 = reader.read(0, SECTOR, "driver descriptor record")
    if be16(block0, 0) != 0x4552 or be16(block0, 2) != SECTOR:
        raise ReceiptError("not a 512-byte APM disk")
    first = reader.read(SECTOR, SECTOR, "partition map")
    if be16(first, 0) != 0x504D:
        raise ReceiptError("missing Apple partition map")
    count = be32(first, 4)
    if not 1 <= count <= min(reader.size // SECTOR - 1, 4096):
        raise ReceiptError("invalid partition map count")
    parts = []
    for i in range(1, count + 1):
        entry = reader.read(i * SECTOR, SECTOR, "partition map entry")
        if be16(entry, 0) != 0x504D or be32(entry, 4) != count:
            raise ReceiptError("inconsistent partition map")
        start, blocks = be32(entry, 8), be32(entry, 12)
        checked_span(start, blocks, reader.size // SECTOR, "partition")
        parts.append({"index": i, "start": start, "blocks": blocks,
                      "name": cstr(entry[16:48]), "type": cstr(entry[48:80])})
    return parts


def select_volume(reader, parts, selector=None):
    hfs = [p for p in parts if p["type"] == "Apple_HFS"]
    valid, rejected = [], []
    for part in hfs:
        try:
            valid.append((part, Volume(reader, part["start"], part["blocks"])))
        except (ReceiptError, struct.error, UnicodeError) as exc:
            rejected.append({"index": part["index"], "name": part["name"], "reason": str(exc)})
    if selector is not None:
        try:
            index = int(selector, 10)
        except ValueError:
            selected = [p for p in hfs if p["name"] == selector]
        else:
            selected = [p for p in hfs if p["index"] == index]
        if len(selected) != 1:
            raise ReceiptError("main-volume selector is absent or ambiguous")
        part = selected[0]
        selected_valid = [(candidate, volume) for candidate, volume in valid
                          if candidate["index"] == part["index"]]
        if not selected_valid:
            reason = next(x["reason"] for x in rejected if x["index"] == part["index"])
            raise ReceiptError(f"selected main volume rejected: {reason}")
        return selected_valid[0][0], selected_valid[0][1], rejected
    if len(valid) != 1:
        detail = json.dumps(rejected, sort_keys=True, separators=(",", ":"))
        raise ReceiptError(f"main HFS+ volume is absent or ambiguous; rejected={detail}; use --main-partition")
    return valid[0][0], valid[0][1], rejected


def identity_from_record(path):
    try:
        text = Path(path).read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise ReceiptError(f"invalid launch record: {exc}") from exc
    if not text.lstrip().startswith("{"):
        fields = {}
        for line in text.splitlines():
            if not line or "=" not in line:
                continue
            key, value = line.split("=", 1)
            # ss-slot-boot writes ata_identity once as an empty placeholder and appends its
            # canonical value later.  Empty placeholders carry no identity; two populated
            # candidates remain ambiguous even when their bytes happen to agree.
            if not value:
                continue
            if key in fields:
                raise ReceiptError(f"multiple populated launch values for {key}")
            fields[key] = value
        result = None
        if all(key in fields for key in ("ata_clone_source_file_id", "ata_clone_source_size",
                                         "ata_clone_source_mtime")):
            try:
                dev, ino = fields["ata_clone_source_file_id"].split(":", 1)
                result = {"dev": int(dev), "ino": int(ino),
                          "size": int(fields["ata_clone_source_size"]),
                          "mtime_sec": int(fields["ata_clone_source_mtime"])}
            except ValueError as exc:
                raise ReceiptError("launch record lacks parseable clone source identity") from exc
        canonical = None
        if "ata_identity" in fields:
            match = re.fullmatch(r"source:.*:size=(\d+):mtime=(\d+):file=(\d+):(\d+)",
                                 fields["ata_identity"])
            if not match:
                raise ReceiptError("launch ata_identity is not a parseable source identity")
            size, mtime, dev, ino = map(int, match.groups())
            canonical = {"dev": dev, "ino": ino, "size": size, "mtime_sec": mtime}
        if result is None:
            result = canonical
        elif canonical is not None and result != canonical:
            raise ReceiptError("conflicting launch source identity aliases")
        if result is None:
            raise ReceiptError("launch record lacks parseable clone source identity")
        if any(value < 0 for value in result.values()):
            raise ReceiptError("launch source identity fields must be nonnegative")
        return result
    try:
        obj = json.loads(text)
    except json.JSONDecodeError as exc:
        raise ReceiptError(f"invalid launch record: {exc}") from exc
    candidates = [obj]
    for key in ("source", "sourceIdentity", "diskSource", "disk_source"):
        if isinstance(obj.get(key), dict):
            candidates.append(obj[key])
    aliases = {"dev": ("dev", "st_dev"), "ino": ("ino", "st_ino"),
               "size": ("size", "st_size"),
               "mtime_ns": ("mtime_ns", "st_mtime_ns", "mtimeNs")}
    complete = []
    for candidate in candidates:
        got = {}
        for canonical, names in aliases.items():
            values = [candidate[n] for n in names if n in candidate]
            if values and any(v != values[0] for v in values):
                raise ReceiptError(f"ambiguous launch source {canonical}")
            if values:
                got[canonical] = values[0]
        if "mtime" in candidate:
            if not isinstance(candidate["mtime"], int) or isinstance(candidate["mtime"], bool):
                raise ReceiptError("launch mtime seconds must be a whole integer")
            got["mtime_sec"] = candidate["mtime"]
        # Exact accepted keys are the aliases above plus mtime (seconds).  A record may bind any
        # nonempty subset actually produced by its launcher; duplicate candidate objects refuse.
        if got:
            complete.append(got)
    if len(complete) != 1:
        raise ReceiptError("launch record must contain one complete source identity")
    if any(not isinstance(v, int) or isinstance(v, bool) or v < 0
           for v in complete[0].values()):
        raise ReceiptError("launch source identity fields must be nonnegative integers")
    return complete[0]


def verify_identity(source, record):
    expected = identity_from_record(record)
    st = os.stat(source, follow_symlinks=False)
    actual = {"dev": st.st_dev, "ino": st.st_ino, "size": st.st_size,
              "mtime_ns": st.st_mtime_ns, "mtime_sec": int(st.st_mtime)}
    if any(actual[key] != value for key, value in expected.items()):
        raise ReceiptError("source identity does not match launch record")


def _paint(intervals, start, end, label, allowed, what):
    if start >= end:
        raise ReceiptError(f"empty {what} interval")
    result = []
    for old_start, old_end, old_label in intervals:
        if old_end <= start or old_start >= end:
            result.append((old_start, old_end, old_label))
            continue
        if old_label not in allowed:
            raise ReceiptError(f"{what} overlaps {old_label}")
        if old_start < start:
            result.append((old_start, start, old_label))
        result.append((max(old_start, start), min(old_end, end), label))
        if old_end > end:
            result.append((end, old_end, old_label))
    merged = []
    for item in sorted(result):
        if merged and merged[-1][1] == item[0] and merged[-1][2] == item[2]:
            merged[-1] = (merged[-1][0], item[1], item[2])
        else:
            merged.append(item)
    return merged


def ownership(parts, volume):
    intervals = [(0, volume.r.size // SECTOR, "unpartitioned")]
    intervals = _paint(intervals, 0, 1 + len(parts), "APM", {"unpartitioned"}, "APM")
    occupied = sorted((p["start"], p["start"] + p["blocks"], p["index"]) for p in parts)
    for previous, current in zip(occupied, occupied[1:]):
        if current[0] < previous[1]:
            raise ReceiptError(f"partition {current[2]} overlaps partition {previous[2]}")
    for p in parts:
        if p["type"].startswith("Apple_Driver"):
            label = "driver"
        elif "patch" in (p["name"] + " " + p["type"]).lower():
            label = "patch"
        elif p["type"] == "Apple_HFS":
            label = "user_data"
        elif p["type"] == "Apple_partition_map":
            label = "APM"
        elif p["type"] == "Apple_Free":
            label = "unpartitioned"
        else:
            label = "other_partition"
        intervals = _paint(intervals, p["start"], p["start"] + p["blocks"], label,
                           {"unpartitioned", "APM"} if label == "APM" else {"unpartitioned"},
                           f"partition {p['index']}")
    if volume.wrapper_mdb_sector is not None:
        for sector in (volume.wrapper_mdb_sector, volume.alt_wrapper_mdb_sector):
            intervals = _paint(intervals, sector, sector + 1, "wrapper MDB",
                               {"user_data"}, "wrapper MDB")
    for sector in (volume.vh_sector, volume.alt_vh_sector):
        intervals = _paint(intervals, sector, sector + 1, "HFS+ VH",
                           {"user_data"}, "HFS+ volume header")
    if volume.annex_bytes:
        intervals = _paint(intervals, volume.hfs_end // SECTOR, volume.volume_end // SECTOR,
                           "hfs_annex", {"user_data"}, "HFS+ annex")
    for fork, label in ((volume.allocation, "allocation bitmap"),
                        (volume.extents, "extents overflow"),
                        (volume.catalog, "catalog")):
        for start, end in volume.sector_ranges(fork):
            intervals = _paint(intervals, start, end, label, {"user_data"}, label)
    return intervals


def interval_label(intervals, sector, starts=None):
    starts = starts if starts is not None else [x[0] for x in intervals]
    index = bisect.bisect_right(starts, sector) - 1
    if index < 0 or not intervals[index][0] <= sector < intervals[index][1]:
        raise ReceiptError(f"changed sector {sector} has no classification")
    return intervals[index][2]


def changed_sector_bytes(source, clone, intervals, chunk_bytes=1024 * 1024,
                         max_changed=DEFAULT_MAX_CHANGED_SECTORS):
    if source.size != clone.size or source.size % SECTOR:
        raise ReceiptError("sector comparison requires equal whole-sector sizes")
    if chunk_bytes < SECTOR or chunk_bytes % SECTOR:
        raise ReceiptError("diff chunk size must be a whole number of sectors")
    if not isinstance(max_changed, int) or isinstance(max_changed, bool) or max_changed < 1:
        raise ReceiptError("max changed sectors must be a positive integer")
    changed, counts = [], {}
    starts = [x[0] for x in intervals]
    for offset in range(0, source.size, chunk_bytes):
        length = min(chunk_bytes, source.size - offset)
        left = source.read(offset, length, "source diff chunk")
        right = clone.read(offset, length, "clone diff chunk")
        if left == right:
            continue
        for within in range(0, length, SECTOR):
            old = left[within:within + SECTOR]
            new = right[within:within + SECTOR]
            if len(old) != SECTOR or len(new) != SECTOR:
                raise ReceiptError("sector comparison produced a partial sector")
            if old == new:
                continue
            sector = (offset + within) // SECTOR
            label = interval_label(intervals, sector, starts)
            offsets = [i for i, pair in enumerate(zip(old, new)) if pair[0] != pair[1]]
            ranges = []
            for changed_at in offsets:
                if ranges and ranges[-1][1] == changed_at:
                    ranges[-1][1] += 1
                else:
                    ranges.append([changed_at, changed_at + 1])
            changed.append({"sector": sector, "class": label, "old": old, "new": new,
                            "changedOffsets": offsets, "changedRanges": ranges})
            if len(changed) > max_changed:
                raise ReceiptError(f"changed sector count exceeds configured cap {max_changed}")
            counts[label] = counts.get(label, 0) + 1
    return changed, counts


def changed_sectors(source, clone, intervals, chunk_bytes=1024 * 1024,
                    max_changed=DEFAULT_MAX_CHANGED_SECTORS):
    """Lightweight schema-v1 scan; trusted callers can request byte material separately."""
    if source.size != clone.size or source.size % SECTOR:
        raise ReceiptError("sector comparison requires equal whole-sector sizes")
    if chunk_bytes < SECTOR or chunk_bytes % SECTOR:
        raise ReceiptError("diff chunk size must be a whole number of sectors")
    if not isinstance(max_changed, int) or isinstance(max_changed, bool) or max_changed < 1:
        raise ReceiptError("max changed sectors must be a positive integer")
    changed, counts, starts = [], {}, [x[0] for x in intervals]
    for offset in range(0, source.size, chunk_bytes):
        length = min(chunk_bytes, source.size - offset)
        left = source.read(offset, length, "source diff chunk")
        right = clone.read(offset, length, "clone diff chunk")
        if left == right:
            continue
        for within in range(0, length, SECTOR):
            if left[within:within + SECTOR] == right[within:within + SECTOR]:
                continue
            sector = (offset + within) // SECTOR
            label = interval_label(intervals, sector, starts)
            changed.append({"sector": sector, "class": label})
            if len(changed) > max_changed:
                raise ReceiptError(f"changed sector count exceeds configured cap {max_changed}")
            counts[label] = counts.get(label, 0) + 1
    return changed, counts


def lifecycle(before, after):
    if before is None and after is None:
        return "absent"
    if before is None:
        return "created"
    if after is None:
        return "deleted"
    if before["cnid"] != after["cnid"]:
        return "catalog_identity_changed"
    if before == after:
        return "unchanged"
    size = before["size"] != after["size"] or before["totalBlocks"] != after["totalBlocks"]
    moved = before["extents"] != after["extents"]
    partial = before.get("extent_coverage") == "partial" or after.get("extent_coverage") == "partial"
    relocate = "primary-extents-relocated" if partial else "relocated"
    return f"resized-and-{relocate}" if size and moved else "resized" if size else relocate


def mutation_bounds(before, after):
    partial = any(record and record.get("extent_coverage") == "partial"
                  for record in (before, after))
    return {"bounded_to_primary_extents": partial,
            "extent_interpretation": ("relocation comparisons cover primary extents only; unseen "
                                      "overflow extents are not compared" if partial else
                                      "all declared extents are represented by primary extents")}


def decode(source_path, clone_path, launch_record=None, main_partition=None,
           max_changed_sectors=DEFAULT_MAX_CHANGED_SECTORS):
    if launch_record:
        verify_identity(source_path, launch_record)
    source, clone = Reader(source_path), Reader(clone_path)
    try:
        if source.size != clone.size or source.size % SECTOR:
            raise ReceiptError("source and clone must have equal whole-sector sizes")
        sparts = parse_apm(source)
        cparts = parse_apm(clone)
        sgeometry = [(p["index"], p["start"], p["blocks"], p["type"]) for p in sparts]
        cgeometry = [(p["index"], p["start"], p["blocks"], p["type"]) for p in cparts]
        if sgeometry != cgeometry:
            raise ReceiptError("partition geometry/type changed; structural comparison is unsafe")
        shfs, sv, rejected = select_volume(source, sparts, main_partition)
        chfs, cv, _clone_rejected = select_volume(clone, cparts, str(shfs["index"]))
        smap, cmap = ownership(sparts, sv), ownership(cparts, cv)
        if smap != cmap:
            raise ReceiptError("filesystem metadata layout changed; classification is ambiguous")
        changed, counts = changed_sectors(source, clone, smap,
                                          max_changed=max_changed_sectors)
        before, after = sv.catalog_named("VM Storage"), cv.catalog_named("VM Storage")
        probe_before = sv.catalog_named("FileMappingProbe")
        probe_after = cv.catalog_named("FileMappingProbe")
        probe_parts = [p for p in sparts if p["name"] == "FileMappingProbe"]
        probe_changed = None if not probe_parts else sum(
            any(p["start"] <= x["sector"] < p["start"] + p["blocks"] for p in probe_parts)
            for x in changed)
        ext_changed = any(x["class"] == "extents overflow" for x in changed)
        return {
            "schema": "newsheep-hfs-disk-mutation-receipt-v1",
            "source": str(source_path), "clone": str(clone_path),
            "mainVolume": {"index": shfs["index"], "name": shfs["name"],
                           "rejectedCandidates": rejected,
                           "hfsAnnexBytes": sv.annex_bytes},
            "changedSectors": changed, "changedSectorCounts": counts,
            "volumeCounterDelta": {k: cv.counters[k] - sv.counters[k] for k in sv.counters},
            "vmStorage": {"source": before, "clone": after,
                          "mutation": lifecycle(before, after),
                          **mutation_bounds(before, after)},
            "controls": {
                "fileMappingProbePartition": {
                    "state": "absent" if not probe_parts else "present",
                    "partition_indexes": [p["index"] for p in probe_parts],
                    "partition_changed_sector_count": probe_changed,
                },
                "fileMappingProbeCatalogRecord": {
                    "source": probe_before, "clone": probe_after,
                    "mutation": lifecycle(probe_before, probe_after),
                    **mutation_bounds(probe_before, probe_after),
                },
                "extentsOverflow": "changed" if ext_changed else "unchanged",
                "userDataSectorCount": counts.get("user_data", 0),
                "interpretation": ("user_data is region classification, not proof of file ownership; "
                                   "zero/unchanged controls do not establish absence of runtime behavior"),
            },
        }
    finally:
        source.close()
        clone.close()


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source")
    p.add_argument("clones", nargs="+")
    p.add_argument("--launch-record", action="append", default=[], metavar="JSON")
    p.add_argument("--main-partition", help="main Apple_HFS partition name or 1-based APM index")
    p.add_argument("--max-changed-sectors", type=int, default=DEFAULT_MAX_CHANGED_SECTORS,
                   help="refuse rather than emit more changed sectors (default: %(default)s)")
    args = p.parse_args(argv)
    if args.launch_record and len(args.launch_record) not in (1, len(args.clones)):
        p.error("supply one launch record for all clones, or one per clone")
    try:
        receipts = []
        for i, clone in enumerate(args.clones):
            record = None if not args.launch_record else args.launch_record[min(i, len(args.launch_record) - 1)]
            receipts.append(decode(args.source, clone, record, args.main_partition,
                                   args.max_changed_sectors))
        json.dump({"receipts": receipts}, sys.stdout, indent=2, sort_keys=True)
        sys.stdout.write("\n")
        return 0
    except (OSError, ReceiptError, UnicodeError, struct.error) as exc:
        print(f"REJECT: {exc}", file=sys.stderr)
        return 5


if __name__ == "__main__":
    raise SystemExit(main())
