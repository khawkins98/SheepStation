"""Inspect prepared MacBinary/PEF identity, not execution or a live exception."""
from __future__ import annotations

import hashlib
import struct

SDK_IMAGE = "ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
WORDS = {
    name: (0x7C651B78, 0x7C862378, 0x38E06A17, cause, 0x7CE33B78, 0x4E800020)
    for name, cause in (("benign", 0x60000000), ("illegal", 0), ("privileged", 0x7CE000A6))
}


def span(data: bytes, offset: int, size: int) -> bytes:
    if offset < 0 or size < 0 or offset + size > len(data):
        raise ValueError("artifact range outside file")
    return data[offset:offset + size]


def resource(data: bytes, kind: bytes, identity: int) -> bytes:
    if len(data) < 16:
        raise ValueError("short resource header")
    data_at, map_at, data_size, map_size = struct.unpack_from(">IIII", data)
    body, table = span(data, data_at, data_size), span(data, map_at, map_size)
    type_at = struct.unpack(">H", span(table, 24, 2))[0]
    count = struct.unpack(">H", span(table, type_at, 2))[0] + 1
    matches = []
    for i in range(count):
        record = span(table, type_at + 2 + i * 8, 8)
        entries, refs = struct.unpack_from(">HH", record, 4)
        if record[:4] != kind:
            continue
        for j in range(entries + 1):
            ref = span(table, type_at + refs + j * 12, 12)
            if struct.unpack_from(">h", ref)[0] == identity:
                offset = int.from_bytes(ref[5:8], "big")
                size = struct.unpack(">I", span(body, offset, 4))[0]
                matches.append(span(body, offset + 4, size))
    if len(matches) != 1:
        raise ValueError("resource identity is missing or duplicated")
    return matches[0]


def inspect(macbinary: bytes) -> dict:
    header = span(macbinary, 0, 128)
    if header[0] or not 1 <= header[1] <= 63 or header[65:73] != b"APPLWP4P":
        raise ValueError("expected MacBinary APPL/WP4P identity")
    data_size, rsrc_size = struct.unpack_from(">II", header, 83)
    pef = span(macbinary, 128, data_size)
    rsrc = span(macbinary, 128 + ((data_size + 127) // 128) * 128, rsrc_size)
    if pef[:12] != b"Joy!peffpwpc":
        raise ValueError("expected PowerPC PEF data fork")
    section_count = struct.unpack(">H", span(pef, 32, 2))[0]
    codes = []
    for i in range(section_count):
        section = span(pef, 40 + i * 28, 28)
        if section[24] == 0:
            unpacked, packed, at = struct.unpack_from(">III", section, 12)
            if unpacked != packed:
                raise ValueError("unexpected packed code section")
            codes.append((i, span(pef, at, packed)))
    found = {}
    for name, words in WORDS.items():
        needle = struct.pack(">6I", *words)
        places = [(i, at) for i, code in codes for at in range(0, len(code), 4)
                  if code[at:at + len(needle)] == needle]
        if len(places) != 1:
            raise ValueError(f"{name} must have exactly one aligned six-word code sequence")
        found[name] = {"section": places[0][0], "section_offset": places[0][1],
                       "cause_offset": places[0][1] + 12,
                       "words": [f"{word:08x}" for word in words]}
    size = resource(rsrc, b"SIZE", -1)
    cfrg = resource(rsrc, b"cfrg", 0)
    if not cfrg:
        raise ValueError("missing code fragment resource body")
    if len(size) != 10:
        raise ValueError("SIZE resource must be ten bytes")
    flags, preferred, minimum = struct.unpack(">HII", size)
    if (flags, preferred, minimum) != (0x0080, 2 << 20, 1 << 20):
        raise ValueError("wrong SIZE flags or preferred/minimum heap")
    return {"type": "APPL", "creator": "WP4P", "data_bytes": len(pef),
            "resource_bytes": len(rsrc), "data_sha256": hashlib.sha256(pef).hexdigest(),
            "resource_sha256": hashlib.sha256(rsrc).hexdigest(),
            "code_fragment_bytes": len(cfrg), "code_fragment_sha256": hashlib.sha256(cfrg).hexdigest(),
            "macbinary_sha256": hashlib.sha256(macbinary).hexdigest(),
            "size_flags": f"{flags:04x}", "preferred_heap": preferred,
            "minimum_heap": minimum, "stubs": found,
            "scope": "prepared bytes only; runtime descriptor, PR, handler and response unmeasured"}
