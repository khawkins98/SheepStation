#!/usr/bin/env python3
"""Extract the PowerPC MacOS/Trampoline ELF payload from a NewWorld Mac OS ROM.

This is the offline, reproducible twin of the emulator's own extractor
(SheepShaver/src/machine/trampoline_loader.cpp: extract_asset_from_rom).

The Trampoline payload is an ET_EXEC ELF embedded VERBATIM inside the CHRP
"Mac OS ROM" container (it is NOT a PEF/'Joy!peff' object -- the ELF wraps the
PPC MacOS image). The emulator locates it by scanning the ROM *file* bytes for
the `\x7fELF` magic and accepting the first candidate whose (size, FNV-1a-64)
match the admitted per-ROM manifest row. We mirror that exactly so the produced
file is byte-identical to what the emulator would extract at boot.

Manifest rows are pinned in SheepShaver/src/include/trampoline_loader.h
(the TRAMP_ASSET_SIZE_* / TRAMP_ASSET_FNV1A64_* / TRAMP_ROM_CONTAINER_MD5_*
families, graduated by #391). This script hard-codes the same three numbers so
it can run without a build.

Usage:
    extract-trampoline-elf.py <rom-file> [-o out.elf] [--family v02.24]

Exit non-zero (and write nothing) if no manifest-matching ELF is found.
"""
import argparse
import hashlib
import sys

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK64 = (1 << 64) - 1

# Pinned manifest rows -- mirror of trampoline_loader.h (#391 graduated admission).
# family -> (admitted_container_md5s, payload_size, payload_fnv1a64)
MANIFEST = {
    "v02.27": (
        ("66210b4f71df8a580eb175f52b9d0f88", "fed4f785146d859d3c1b7fca42c07d9a"),
        94144,
        0xD48D6AB1ECA34849,
    ),  # Mac OS ROM 9.0.1 and 8.8.1
    "v02.24": (("f97d43821fea307578697a64b1705f8b",), 94144, 0xD48D6AB1ECA34849),  # "8.4" / 9.2.1 media
    "v02.28": (
        ("d69b40cf8fe0fa00c98c75dd41e888d4", "9dfbd3d5e43706ae44dfde03dd4ad6a0"),
        94216,
        0x050D80953A957ECD,
    ),  # 9.2.2 universal and MacOS9Lives 10.2.1
}

ELF_MAGIC = b"\x7fELF"


def fnv1a64(data: bytes) -> int:
    h = FNV_OFFSET
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


def pick_family(rom: bytes, requested: str | None) -> str:
    md5 = hashlib.md5(rom).hexdigest()
    if requested:
        row = MANIFEST.get(requested)
        if row and md5 not in row[0]:
            print(f"warning: --family {requested} expects container md5 in {', '.join(row[0])}, "
                  f"but this ROM is {md5}", file=sys.stderr)
        return requested
    for fam, (cmd5s, _, _) in MANIFEST.items():
        if md5 in cmd5s:
            return fam
    known = ", ".join(f"{k}={'|'.join(v[0])}" for k, v in MANIFEST.items())
    sys.exit(f"error: ROM container md5 {md5} matches no admitted manifest row (known: {known})")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rom", help="NewWorld 'Mac OS ROM' container file")
    ap.add_argument("-o", "--out", help="output ELF path (default: <rom>.MacOS.elf)")
    ap.add_argument("--family", help="force a manifest family (v02.24/v02.27/v02.28)")
    args = ap.parse_args()

    with open(args.rom, "rb") as f:
        rom = f.read()

    family = pick_family(rom, args.family)
    _, size, want_fnv = MANIFEST[family]
    print(f"ROM      : {args.rom}", file=sys.stderr)
    print(f"ROM md5  : {hashlib.md5(rom).hexdigest()}  ({len(rom)} bytes)", file=sys.stderr)
    print(f"family   : {family}  (payload size {size}, want FNV-1a-64 {want_fnv:016x})",
          file=sys.stderr)

    # Scan for the ELF magic; accept first candidate matching (size, fnv). Same
    # order/semantics as extract_asset_from_rom().
    i = rom.find(ELF_MAGIC)
    while i != -1 and i + size <= len(rom):
        cand = rom[i:i + size]
        got = fnv1a64(cand)
        if got == want_fnv:
            out = args.out or (args.rom + ".MacOS.elf")
            with open(out, "wb") as f:
                f.write(cand)
            print(f"[EXTRACTED] {size}-byte {family} payload at ROM offset {i} "
                  f"(0x{i:x}), FNV-1a-64 {got:016x}", file=sys.stderr)
            print(f"out      : {out}", file=sys.stderr)
            print(f"out md5  : {hashlib.md5(cand).hexdigest()}", file=sys.stderr)
            print(f"out sha256: {hashlib.sha256(cand).hexdigest()}", file=sys.stderr)
            print(f"elf hdr  : {cand[:20].hex()}", file=sys.stderr)
            return 0
        print(f"  ELF magic at 0x{i:x} but FNV {got:016x} != want (skip)", file=sys.stderr)
        i = rom.find(ELF_MAGIC, i + 1)

    sys.exit("error: no manifest-matching ELF payload found in the ROM")


if __name__ == "__main__":
    sys.exit(main())
