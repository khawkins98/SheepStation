#!/usr/bin/env python3
"""Heuristically inspect classic NameRegistry EMDN/EMPN records in a RAM dump.

This is an offline, read-only diagnostic.  It recognizes private in-memory
records by their magic and measured field offsets; it does not call the public
NameRegistry API and therefore cannot prove that a record is live or linked.
"""

import argparse
import struct
import sys


EMDN_MAGIC = b"EMDN"
EMPN_MAGIC = b"EMPN"
DEFAULT_GUEST_BASE = 0x10000000
DEFAULT_PREVIEW_BYTES = 32
MAX_INLINE_NAME = 128


class RamDump:
    def __init__(self, data, guest_base):
        self.data = data
        self.guest_base = guest_base

    @property
    def size(self):
        return len(self.data)

    def guest_address(self, offset):
        return self.guest_base + offset

    def offset(self, guest_address):
        offset = guest_address - self.guest_base
        if 0 <= offset < self.size:
            return offset
        return None

    def read_u32(self, guest_address):
        offset = self.offset(guest_address)
        if offset is None or offset + 4 > self.size:
            return None
        return struct.unpack_from(">I", self.data, offset)[0]

    def read_inline_name(self, guest_address, max_length=MAX_INLINE_NAME):
        offset = self.offset(guest_address)
        if offset is None:
            return None
        limit = min(self.size, offset + max_length + 1)
        end = self.data.find(b"\0", offset, limit)
        if end < 0 or end == offset:
            return None
        raw = self.data[offset:end]
        if not all(0x20 <= byte < 0x7f for byte in raw):
            return None
        return raw.decode("ascii")


def _magic_offsets(data, magic):
    start = 0
    while True:
        offset = data.find(magic, start)
        if offset < 0:
            return
        yield offset
        start = offset + 1


def find_entries(ram_dump):
    """Return valid-looking EMDN records as ``{"address", "name"}`` mappings."""
    entries = []
    for offset in _magic_offsets(ram_dump.data, EMDN_MAGIC):
        address = ram_dump.guest_address(offset)
        name = ram_dump.read_inline_name(address + 0x20)
        if name is not None:
            entries.append({"address": address, "name": name})
    return entries


def find_properties(ram_dump, entry_addresses):
    """Group EMPN records by their measured owner pointer at offset +0x08."""
    by_owner = {address: [] for address in entry_addresses}
    for offset in _magic_offsets(ram_dump.data, EMPN_MAGIC):
        address = ram_dump.guest_address(offset)
        owner = ram_dump.read_u32(address + 0x08)
        if owner not in by_owner:
            continue
        by_owner[owner].append({
            "address": address,
            "name": ram_dump.read_inline_name(address + 0x18),
            "size": ram_dump.read_u32(address + 0x10),
            "value": ram_dump.read_u32(address + 0x14),
        })
    return by_owner


def format_preview(ram_dump, size, value_address, preview_bytes):
    if size is None or value_address is None:
        return "<incomplete EMPN header>"
    if size == 0:
        return "<empty>"
    if value_address == 0:
        return "<null pointer>"

    offset = ram_dump.offset(value_address)
    if offset is None:
        return "<pointer outside dump>"

    available = ram_dump.size - offset
    count = min(size, preview_bytes, available)
    raw = ram_dump.data[offset:offset + count]
    hex_part = raw.hex(" ")
    ascii_part = "".join(chr(byte) if 0x20 <= byte < 0x7f else "." for byte in raw)
    result = "hex=[{}] ascii={!r}".format(hex_part, ascii_part)
    if size > available:
        result += " [value exceeds dump]"
    elif size > count:
        result += " [preview {}/{} bytes]".format(count, size)
    return result


def _parse_int(value):
    try:
        parsed = int(value, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc))
    if not 0 <= parsed <= 0xffffffff:
        raise argparse.ArgumentTypeError("must be a 32-bit unsigned guest address")
    return parsed


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="Inspect heuristic EMDN/EMPN NameRegistry records in a RAM dump.")
    parser.add_argument("dump", help="raw RAM dump path")
    parser.add_argument(
        "--guest-base", type=_parse_int, default=DEFAULT_GUEST_BASE,
        help="guest address corresponding to dump offset 0 (default: 0x10000000)")
    parser.add_argument(
        "--name", action="append", default=[], metavar="SUBSTRING",
        help="show node names containing SUBSTRING (case-insensitive; repeatable)")
    parser.add_argument(
        "--preview-bytes", type=int, default=DEFAULT_PREVIEW_BYTES, metavar="N",
        help="maximum property value preview (default: 32)")
    args = parser.parse_args(argv)
    if args.preview_bytes < 0:
        parser.error("--preview-bytes must be non-negative")
    return args


def run(args):
    with open(args.dump, "rb") as dump_file:
        data = dump_file.read()
    if args.guest_base + len(data) > 0x100000000:
        raise ValueError("dump extends beyond the 32-bit guest address space")

    ram_dump = RamDump(data, args.guest_base)
    entries = find_entries(ram_dump)
    filters = [value.casefold() for value in args.name]
    selected = [
        entry for entry in entries
        if not filters or any(value in entry["name"].casefold() for value in filters)
    ]
    properties = find_properties(ram_dump, [entry["address"] for entry in selected])

    print(
        "dump={} guest_base=0x{:08x} bytes={} emdn={} matched={}".format(
            args.dump, args.guest_base, len(data), len(entries), len(selected)))
    for entry in selected:
        address = entry["address"]
        print("EMDN 0x{:08x} name={!r}".format(address, entry["name"]))
        node_properties = properties[address]
        if not node_properties:
            print("  (no associated EMPN properties found)")
            continue
        for prop in node_properties:
            name = repr(prop["name"]) if prop["name"] is not None else "<invalid-name>"
            size = str(prop["size"]) if prop["size"] is not None else "?"
            value_pointer = (
                "0x{:08x}".format(prop["value"])
                if prop["value"] is not None else "?")
            preview = format_preview(
                ram_dump, prop["size"], prop["value"], args.preview_bytes)
            print(
                "  EMPN 0x{:08x} name={} size={} value_ptr={} preview={}".format(
                    prop["address"], name, size, value_pointer, preview))
    return 0


def main(argv=None):
    args = parse_args(argv)
    try:
        return run(args)
    except (OSError, ValueError) as exc:
        print("ss-nr-walk: {}".format(exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
