"""Classic icon suites and the unnamed resource maps used by Retro68."""

import io
from itertools import product
import struct


def suite(pngs):
    # Pillow is needed only for a host explicitly generating Finder icons.
    from PIL import Image

    # Classic 8-bit system CLUT. Use the 215 nonblack cube entries and
    # index 255 for black. The intermediate indices are extra colour ramps.
    palette = list(product(range(255, -1, -51), repeat=3))[:-1]
    ramps = [238, 221, 187, 170, 136, 119, 85, 68, 34, 17]
    palette.extend((r, 0, 0) for r in ramps)
    palette.extend((0, g, 0) for g in ramps)
    palette.extend((0, 0, b) for b in ramps)
    palette.extend((v, v, v) for v in ramps + [0])
    indexed = Image.new("P", (1, 1))
    indexed.putpalette(bytes(c for rgb in palette for c in rgb))
    result = {}
    for n, mono, color in ((32, b"ICN#", b"icl8"), (16, b"ics#", b"ics8")):
        source = n if n in pngs else 48
        with Image.open(io.BytesIO(pngs[source]), formats=["PNG"]) as im:
            if im.size != (source, source) or im.is_animated:
                raise ValueError("unexpected icon dimensions or animation")
            rgba = im.convert("RGBA")
        if source != n:
            rgba = rgba.resize((n, n), Image.Resampling.LANCZOS)
        # One-bit Finder masks use MSB-first opaque pixels. Keep exterior
        # pixels white in the palette and zero in both monochrome planes.
        mask = rgba.getchannel("A").point(lambda a: 255 if a >= 128 else 0, "1")
        if not mask.getbbox():
            raise ValueError("empty icon mask")
        rgb = Image.new("RGB", (n, n), "white")
        rgb.paste(rgba.convert("RGB"), mask=mask)
        bits = rgb.convert("L").point(lambda v: 255 if v < 160 else 0, "1")
        result[mono] = bits.tobytes() + mask.tobytes()
        result[color] = rgb.quantize(
            palette=indexed, dither=Image.Dither.NONE
        ).tobytes()
    return result


def bundle(creator, name, pngs):
    # Match the Guest Tools setup launcher's FREF and BNDL mappings.
    # Resource 128 registers the application suite. The separate -16455
    # suite supplies a direct custom icon before the desktop DB is ready.
    additions = {
        creator: [(0, bytes([len(name)]) + name.encode("ascii"))],
        b"FREF": [(128, b"APPL\0\0\0")],
        b"BNDL": [
            (
                128,
                struct.pack(
                    ">4sHH4sHHH4sHHH",
                    creator,
                    0,
                    1,
                    b"FREF",
                    0,
                    0,
                    128,
                    b"ICN#",
                    0,
                    0,
                    128,
                ),
            )
        ],
    }
    for kind, payload in suite(pngs).items():
        additions[kind] = [(-16455, payload), (128, payload)]
    return additions


def extend(fork, additions):
    # Keep the original data area and every original reference byte intact.
    # Only the compact unnamed Retro68 layout is accepted. A changed build
    # must be inspected before we can safely relocate its map.
    if len(fork) < 16:
        raise ValueError("truncated resource fork")
    base, offset, size, length = struct.unpack_from(">4I", fork)
    if (
        base != 256
        or base + size != offset
        or length < 28 + 2 + 8 * 4 + 12 * 4
        or length > 32767
        or offset + length != len(fork)
    ):
        raise ValueError("unexpected resource fork bounds")
    old = fork[offset:]
    start, end, count = struct.unpack_from(">HHH", old, 24)
    if start != 28 or end != length or count != 3:
        raise ValueError("expected four unnamed resource types")
    types = {}
    cursor = 2 + 8 * (count + 1)
    for i in range(count + 1):
        kind, last, relative = struct.unpack_from(">4sHH", old, start + 2 + i * 8)
        if kind in types or relative != cursor:
            raise ValueError("overlapping resource types")
        cursor += 12 * (last + 1)
        if start + cursor > length:
            raise ValueError("truncated reference list")
        refs = old[start + relative : start + cursor]
        for _, name, flags, handle in struct.iter_unpack(">hHII", refs):
            pos = base + (flags & 0xFFFFFF)
            if (
                name != 0xFFFF
                or handle
                or pos + 4 > offset
                or pos + 4 + struct.unpack_from(">I", fork, pos)[0] > offset
            ):
                raise ValueError("invalid resource reference")
        types[kind] = refs
    if set(types) != {b"MBAR", b"MENU", b"SIZE", b"cfrg"} or start + cursor != length:
        raise ValueError("unrecognized Retro68 template")
    data = bytearray(fork[:offset])
    for kind, resources in additions.items():
        if kind in types:
            raise ValueError("resource type collision")
        refs = bytearray()
        for rid, value in resources:
            refs.extend(
                struct.pack(">hHII", rid, 0xFFFF, 0x20000000 | (len(data) - base), 0)
            )
            data.extend(struct.pack(">I", len(value)) + value)
        types[kind] = refs
    table = bytearray(struct.pack(">H", len(types) - 1))
    refs = bytearray()
    for kind, records in types.items():
        table.extend(
            struct.pack(
                ">4sHH", kind, len(records) // 12 - 1, 2 + 8 * len(types) + len(refs)
            )
        )
        refs.extend(records)
    updated = bytearray(old[:28]) + table + refs
    struct.pack_into(">H", updated, 26, len(updated))
    struct.pack_into(">4I", data, 0, base, len(data), len(data) - base, len(updated))
    updated[:16] = data[:16]
    return bytes(data + updated)
