#!/usr/bin/env python3
"""Enumerate EVERY parcel in a NewWorld ROM's compressed 'prcl' container.

Mirrors openfirmware_ci.cpp's extract_via_cuda_prop_parcel walker: parcel chain
starts at container+0x14, next-chained via the first BE cell; +4 = 4cc type,
+0x0c = flags (flags & 0xc => device-matched).

Prints, per parcel: offset, type, flags, and the interesting tag literals found
in its header window (device-match keys, lzss descriptors, name).
"""
import re, sys, struct

def be32(b, o): return struct.unpack_from(">I", b, o)[0]

def slice_prcl(data):
    if data[:11] != b"<CHRP-BOOT>":
        sys.exit("not a <CHRP-BOOT> container")
    txt = data[:0x4000].decode("latin-1")
    def const(name):
        m = re.search(r"([0-9a-fA-FxX]+)\s+constant\s+" + name, txt)
        return int(m.group(1), 16) if m else None
    off = const("parcels-offset") or const("lzss-offset")
    siz = const("parcels-size") or const("lzss-size")
    if off is None or siz is None:
        sys.exit("no parcels-offset/size in boot script")
    return off, siz

def cstr(b, o, limit=128):
    e = o
    while e < len(b) and b[e] and e - o < limit:
        e += 1
    return b[o:e].decode("latin-1", "replace")

def main():
    rom = sys.argv[1]
    data = open(rom, "rb").read()
    off, siz = slice_prcl(data)
    C = data[off:off + siz]
    print(f"# {rom}\n# prcl @0x{off:x} size 0x{siz:x} magic={C[:4]!r}\n")

    p = 0x14
    n = 0
    while p + 16 <= siz:
        nxt = be32(C, p + 0x00)
        typ = C[p + 4:p + 8].decode("latin-1", "replace")
        flags = be32(C, p + 0x0c)
        hi = nxt if (nxt and nxt <= siz) else siz
        region = min(hi - p, 0x400)
        H = C[p:p + region]
        # every printable tag-ish literal in the header window
        tags = sorted(set(t.decode() for t in re.findall(rb"[ -~]{4,}", H)))
        n += 1
        print(f"[{n:3d}] @0x{p:06x} type={typ!r} flags=0x{flags:x} "
              f"{'DEVICE-MATCHED' if flags & 0xc else ''} next=0x{nxt:x} region=0x{region:x}")
        for t in tags:
            print(f"        {t!r}")
        if not nxt or nxt <= p or nxt > siz:
            break
        p = nxt
    print(f"\n# {n} parcels")

main()
