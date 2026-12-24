"""Bounded, read-only HFS+ fork resolution for boot-media ROM discovery.

TN1150 permits catalog/user forks to continue in the extents B-tree, keyed by
CNID, fork type and cumulative *logical* allocation block. The diagnostic disk
receipt reader deliberately reports primary-only coverage; keep that contract
unchanged and resolve complete forks only in this product reader.

The reused B-tree parser checks bounded node/map/leaf structure. This reader
does not prove index reachability, allocation ownership or filesystem integrity.
"""
from __future__ import annotations

import bisect
import struct
import sys
from pathlib import Path

_DIAG_DIR = str(Path(__file__).resolve().parents[1] / "diagnostics")
if _DIAG_DIR not in sys.path:
    sys.path.insert(0, _DIAG_DIR)

import ns_hfs_disk_receipt as plus


MAX_CATALOG_BYTES = 64 * 1024 * 1024
MAX_OVERFLOW_BYTES = 16 * 1024 * 1024
MAX_OVERFLOW_RECORDS = 65536
CATALOG_CNID = 4


def _descriptors(raw, offset, what):
    """Decode the eight packed descriptors without collapsing a malformed gap."""
    extents, ended = [], False
    for index in range(8):
        start, count = struct.unpack_from(">II", raw, offset + index * 8)
        if not count:
            if start:
                raise plus.ReceiptError(f"{what} empty extent has a nonzero start")
            ended = True
        elif ended:
            raise plus.ReceiptError(f"{what} has an extent after an empty descriptor")
        else:
            extents.append(plus.Extent(start, count))
    return extents


def parse_fork(raw, offset):
    fork = plus.parse_fork(raw, offset)
    fork.extents = _descriptors(raw, offset + 16, "fork")
    return fork


class RomVolume(plus.Volume):
    def __init__(self, reader, part_start, part_count):
        self._overflow = None
        super().__init__(reader, part_start, part_count)
        header = reader.read(self.base + 1024, 512, "HFS+ volume header")
        self.allocation = parse_fork(header, 112)
        self.extents = parse_fork(header, 192)
        self.catalog = parse_fork(header, 272)
        for fork, label in ((self.allocation, "allocation bitmap"),
                            (self.extents, "extents overflow"),
                            (self.catalog, "catalog")):
            self._validate_fork(fork, label)
        # Discovery never reads the allocation bitmap. Its primary extents are
        # checked for geometry only; accepting catalog overflow is not a claim
        # of allocated-block ownership or general filesystem consistency.
        self.catalog = self.resolve_fork(self.catalog, CATALOG_CNID)
        # The private resolved catalog remains immutable for this discovery.
        # Its cached logical index must describe these exact validated extents.
        offsets = [0]
        for extent in self.catalog.extents:
            offsets.append(offsets[-1] + extent.count * self.block_size)
        self._catalog_offsets = offsets

    def _validate_fork(self, fork, what):
        if not fork.logical_size or not fork.total_blocks:
            raise plus.ReceiptError(f"empty required {what} fork")
        self._validate_file_fork(fork, what)
        if what == "catalog" and fork.logical_size > MAX_CATALOG_BYTES:
            raise plus.ReceiptError("The HFS+ catalog exceeds the bounded ROM discovery limit")
        if what == "extents overflow":
            if fork.logical_size > MAX_OVERFLOW_BYTES:
                raise plus.ReceiptError("The HFS+ extents overflow tree exceeds the discovery limit")
            # TN1150 excludes this special file from overflow storage. All of its
            # blocks must be in the volume header; guessing self-extents could
            # turn unrelated bytes into catalog/ROM content.
            if sum(x.count for x in fork.extents) != fork.total_blocks:
                raise plus.ReceiptError("extents overflow primary extents are incomplete")

    def _validate_file_fork(self, fork, what):
        super()._validate_file_fork(fork, what)
        if fork.total_blocks > self.total_blocks:
            raise plus.ReceiptError(f"{what} totalBlocks exceeds the volume")
        if sum(x.count for x in fork.extents) > fork.total_blocks:
            raise plus.ReceiptError(f"{what} extents exceed totalBlocks")

    def _overflow_records(self):
        if self._overflow is not None:
            return self._overflow
        records = plus.btree_records(self.read_fork(self.extents, "extents overflow"),
                                     "extents overflow")
        if len(records) > MAX_OVERFLOW_RECORDS:
            raise plus.ReceiptError("Too many HFS+ extents overflow records for ROM discovery")
        lookup, previous = {}, None
        for raw in records:
            if len(raw) != 76 or plus.be16(raw, 0) != 10:
                raise plus.ReceiptError("Invalid HFS+ extents overflow record length")
            fork_type, file_id, start_block = raw[2], plus.be32(raw, 4), plus.be32(raw, 8)
            if fork_type not in (0, 255):
                raise plus.ReceiptError("Invalid HFS+ extents overflow fork type")
            # TN1150 says to ignore the pad byte. The comparison order is CNID,
            # fork type, logical startBlock; physical extent starts are unrelated.
            key = (file_id, fork_type, start_block)
            if previous is not None and key <= previous:
                raise plus.ReceiptError("Duplicate or unordered HFS+ extents overflow keys")
            previous = key
            extents = _descriptors(raw, 12, "extents overflow record")
            if not extents:
                raise plus.ReceiptError("Empty HFS+ extents overflow record")
            for extent in extents:
                plus.checked_span(extent.start, extent.count, self.total_blocks,
                                  "extents overflow record")
            lookup[key] = extents
        self._overflow = lookup
        return lookup

    def resolve_fork(self, fork, file_id, fork_type=0):
        """Require exact contiguous logical coverage before reading any payload.

        This validates the selected fork, not allocation-bitmap ownership or the
        whole filesystem. Never borrow another CNID/resource fork, infer a missing
        extent from adjacency, or read allocation padding past logical_size.
        """
        self._validate_file_fork(fork, "selected fork")
        extents = list(fork.extents)
        covered = sum(x.count for x in extents)
        if covered == fork.total_blocks:
            # Inline forks do not consult the overflow tree. This fast path
            # validates their own extents, not consistency of unused tree keys.
            return fork
        if len(extents) != 8:
            raise plus.ReceiptError("Incomplete primary/overflow extent descriptor group")
        records = self._overflow_records()
        consumed = set()
        while covered < fork.total_blocks:
            # Each non-final descriptor group contains eight entries (TN1150).
            # An earlier empty descriptor cannot authorize a jump into overflow.
            if len(extents) % 8:
                raise plus.ReceiptError("Incomplete primary/overflow extent descriptor group")
            key = (file_id, fork_type, covered)
            extra = records.get(key)
            if extra is None:
                raise plus.ReceiptError(f"Missing extents overflow record for CNID {file_id} "
                                        f"fork {fork_type} at logical block {covered}")
            consumed.add(key)
            extents.extend(extra)
            covered += sum(x.count for x in extra)
            if covered > fork.total_blocks:
                raise plus.ReceiptError("Extents overflow coverage exceeds fork totalBlocks")
        # Once this fork requires the tree, all its records must describe the
        # exact chain. Stray keys within an earlier group or past totalBlocks
        # are conflicting logical coverage, even if the ROM bytes fit already.
        selected = {key for key in records if key[:2] == (file_id, fork_type)}
        if selected != consumed:
            raise plus.ReceiptError("Unexpected extents overflow records for the selected fork")
        resolved = plus.Fork(fork.logical_size, fork.total_blocks, extents)
        self._validate_file_fork(resolved, "resolved fork")
        return resolved

    def fork_physical_spans(self, fork, logical_start, logical_end, what):
        if fork is not self.catalog:
            return super().fork_physical_spans(fork, logical_start, logical_end, what)
        if not (isinstance(logical_start, int) and isinstance(logical_end, int) and
                0 <= logical_start <= logical_end <= fork.logical_size):
            raise plus.ReceiptError(f"invalid {what} fork-logical span")
        # The resolved catalog was already validated once. Rechecking/scanning
        # every extent for every catalog record would multiply two media-sized
        # inputs; indexed logical offsets bound work to the intersecting extents.
        # This maps provenance only, not allocation bitmap ownership.
        spans, position = [], logical_start
        if position == logical_end:
            return spans
        index = bisect.bisect_right(self._catalog_offsets, position) - 1
        while position < logical_end:
            extent = fork.extents[index]
            end = min(logical_end, self._catalog_offsets[index + 1])
            start = (self.base + extent.start * self.block_size
                     + position - self._catalog_offsets[index])
            spans.append({"start": start, "end": start + end - position})
            position, index = end, index + 1
        return spans
