"""Diagnostic-only Finder 9.2.2 hypothesis from FINDER-PASSIVE-INSPECTION-SPIKE.md.

The caller supplies a lease-bound, deadline-limited logical memory reader and
qualifies Finder foreground and window ownership before and after the sample.
These private records establish neither input focus nor a safe Open target.
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass


class SelectionUnknown(ValueError):
    """The entire sample is unusable, including any items read so far."""


@dataclass(frozen=True)
class Item:
    name: str
    catalog_id: int
    selected: bool


@dataclass(frozen=True)
class Selection:
    parent_id: int
    items: tuple[Item, ...]


def _word(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 4], "big")


def _identity(record: bytes) -> int:
    catalog_id = _word(record, 0x44)
    if catalog_id != _word(record, 0x180) or catalog_id in (0, 0xFFFFFFFF):
        raise SelectionUnknown("catalog identity")
    return catalog_id


def read_selection(read: Callable[[int, int], bytes], window_ptr: int, *,
                   vm_declined: bool = False) -> Selection:
    """Return all children in observed array order. Transport errors propagate.

    For n children both passes together cost 12 + 4n reads and 1432 + 848n
    payload bytes. The pointer block must fit in one child-sized read.
    """
    samples: dict[int, bytes] = {}
    spans: list[tuple[int, int]] = []
    if type(vm_declined) is not bool:
        raise SelectionUnknown("unknown VM state")

    # On the 256 MiB VM-declined arm, large directories placed tables and
    # children in two more bands. Round those bands to 64 KiB, leaving
    # the unsampled gaps inaccessible. The caller binds the arm. Never
    # retry a read under another VM policy.
    if vm_declined:
        arenas = (
            (0x0E900000, 0x0EF00000),
            (0x0F060000, 0x0F070000),
            (0x0F080000, 0x0F0A0000),
        )
    else:
        arenas = ((0x38000000, 0x40000000),)

    def fits(ptr: int, length: int) -> bool:
        return any(low < ptr and ptr + length <= high for low, high in arenas)

    def fetch(ptr: int, length: int, *, window: bool = False, name: bool = False) -> bytes:
        # The WindowRecord itself can be outside the private arena.
        if type(ptr) is not int or ptr % 2 or not 1 <= length <= 0x184:
            raise SelectionUnknown("pointer range")
        if window:
            if ptr <= 0x10000 or ptr + length > 0x40000000:
                raise SelectionUnknown("pointer range")
        elif not fits(ptr, length):
            raise SelectionUnknown("pointer range")
        if any(start <= ptr < end for start, end in spans):
            raise SelectionUnknown("aliased pointer")
        data = read(ptr, length)
        if type(data) is not bytes or len(data) != length:
            raise SelectionUnknown("incomplete record")
        # A Pascal name may be allocated immediately before another record.
        # Only the length byte and its payload belong to the name.
        end = ptr + (1 + data[0] if name else length)
        if any(ptr < start < end for start, _ in spans):
            raise SelectionUnknown("overlapping records")
        spans.append((ptr, end))
        samples[ptr] = data
        return data

    window = fetch(window_ptr, 0x9C, window=True)
    if window[0x6C:0x70] != b"\x00\x14\x01\x01":
        raise SelectionUnknown("window kind or activation")
    ref = fetch(_word(window, 0x98), 0x90)
    if _word(ref, 0x8C) != window_ptr:
        raise SelectionUnknown("window backlink")
    parent_ptr = _word(ref, 0x40)
    parent = fetch(parent_ptr, 0x184)
    parent_id = _identity(parent)
    if parent_id != 2 and parent_id < 16:
        raise SelectionUnknown("reserved parent ID")

    # The two size fields must agree before reading even one child pointer.
    # Neither the allocation size nor T+32 (view dependent) is a count.
    table = fetch(_word(parent, 0x2C), 16)
    size = _word(table, 12)
    # Both arms have been sampled with 33, 64 and 96 children.
    # At 96 the two passes total 396 reads and 82,840 payload bytes.
    if not 4 <= size <= 96 * 4 or size % 4:
        raise SelectionUnknown("unsupported array size")
    array_ptr = _word(table, 8)
    header = fetch(array_ptr, 12)
    capacity = _word(header, 0)
    if (_word(header, 4) != 12 + size or _word(header, 8) != 0
            or capacity % 4 or not 12 + size <= capacity <= 4096
            or not fits(array_ptr, capacity)):
        raise SelectionUnknown("array header")
    # Reserve allocation slack without using it to size the pointer read.
    # The array header itself already passed the overlap checks in fetch.
    if any(array_ptr < start < array_ptr + capacity for start, _ in spans):
        raise SelectionUnknown("overlapping array")
    pointers = fetch(array_ptr + 12, size)
    if capacity > 12 + size:
        spans.append((array_ptr + 12 + size, array_ptr + capacity))

    items: list[Item] = []
    ids = {parent_id}
    names: set[str] = set()
    for offset in range(0, size, 4):
        child = fetch(_word(pointers, offset), 0x184)
        if _word(child, 0x28) != parent_ptr:
            raise SelectionUnknown("parent backlink")
        catalog_id = _identity(child)
        if catalog_id < 16 or catalog_id in ids:
            raise SelectionUnknown("reserved or repeated child ID")
        ids.add(catalog_id)
        pascal = fetch(_word(child, 0x24), 32, name=True)
        length = pascal[0]
        if not 1 <= length <= 31:
            raise SelectionUnknown("name length")
        name = pascal[1:length + 1].decode("mac_roman")
        if ":" in name or not name.isprintable() or name.casefold() in names:
            raise SelectionUnknown("unsupported or repeated name")
        names.add(name.casefold())
        items.append(Item(name, catalog_id, bool(child[0x164] & 8)))

    if bool(parent[0x164] & 8) == any(item.selected for item in items):
        raise SelectionUnknown("parent highlight disagreement")

    # Revisit leaves before their anchors. This detects drift in the sampled
    # bytes, including names and highlight flags, but cannot exclude ABA.
    for ptr, original in reversed(samples.items()):
        current = read(ptr, len(original))
        if type(current) is not bytes or current != original:
            raise SelectionUnknown("record changed")
    return Selection(parent_id, tuple(items))
