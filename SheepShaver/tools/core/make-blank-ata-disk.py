#!/usr/bin/env python3
"""Create an empty, WRITABLE APM/ATA disk for the guest to install onto.

Why this exists: the 9.2.2 install volume copied off a CD carries the `xboo`
id=1 "original media" resource, so it bombs with SysError $76 unless the boot
volume mounts write-protected (#317). A locked boot volume cannot host a
benchmark -- the Finder cannot even create its desktop folder. The way out is
not to work around the bomb but to avoid it: boot the real installer CD and let
it install onto a fresh disk, which produces a System without that constraint.

This builds the install target: an empty HFS volume wrapped as an APM disk with
the clean-room ATA driver, partition marked WRITABLE.

  Usage:
    make-blank-ata-disk.py --out DISK --size-mb 2048 [--name "Macintosh HD"]
                           [--boot-blocks-from <bare-HFS or APM image>]

BOOT BLOCKS: `apm.wrap_hfs_with_driver` requires an 'LK' signature at block 0,
because it normally wraps an already-bootable volume. A freshly initialized
volume has none. Real Mac disk initialization (Drive Setup) writes standard boot
blocks at format time and the installer replaces them when it blesses a System
Folder, so stamping them here is what the guest would see anyway. By default the
1024-byte boot-block region is copied from --boot-blocks-from; failing that a
minimal 'LK' signature is written. Either way the installer overwrites it.
"""
import argparse
import os
import sys

_TOOLS = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
for _sub in (_TOOLS, os.path.join(_TOOLS, "core")):
    if _sub not in sys.path:
        sys.path.insert(0, _sub)

try:
    import machfs
except ImportError:
    sys.exit("machfs not installed. Try: SheepShaver/e2e/.venv/bin/pip install machfs")

import apm
import ata_driver

BS = 512
BOOTBLK = 1024


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--size-mb", type=int, default=2048)
    ap.add_argument("--name", default="Macintosh HD")
    ap.add_argument("--boot-blocks-from", default=None,
                    help="image to copy the 1024-byte boot-block region from")
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()

    if os.path.exists(args.out) and not args.force:
        sys.exit(f"refusing to overwrite {args.out} (use --force)")

    size = args.size_mb * 1024 * 1024
    v = machfs.Volume()
    v.name = args.name
    hfs = bytearray(v.write(size, align=512))

    # Boot blocks: see the module docstring.
    stamped = "minimal 'LK' signature"
    if args.boot_blocks_from:
        src = open(args.boot_blocks_from, "rb").read()
        off = None
        if src[0:2] == b"LK":
            off = 0                      # bare HFS
        else:
            try:                          # APM: find the first Apple_HFS with LK
                _, src_parts = apm.parse(src)
                for p in src_parts:
                    if p.type == "Apple_HFS" and apm.is_lk(src, p.start):
                        off = p.start * BS
                        break
            except Exception:
                off = None
        if off is None:
            sys.exit(f"{args.boot_blocks_from}: no 'LK' boot blocks found to copy")
        hfs[0:BOOTBLK] = src[off:off + BOOTBLK]
        stamped = f"copied from {os.path.basename(args.boot_blocks_from)}"
    else:
        hfs[0:2] = b"LK"

    disk = apm.wrap_hfs_with_driver(bytes(hfs), ata_driver.driver_image(),
                                    writable=True, name=args.name)

    tmp = args.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(disk)
    os.replace(tmp, args.out)

    # Verify what we just wrote rather than trusting the builder.
    raw = open(args.out, "rb").read()
    _, parts = apm.parse(raw)
    hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
    if not hfs_parts:
        sys.exit("VERIFY FAILED: no Apple_HFS partition in the output")
    p = hfs_parts[0]
    writable = p.writable
    print(f"wrote {args.out} ({len(disk)/1e6:.1f} MB)")
    print(f"  volume name  : {args.name}")
    print(f"  boot blocks  : {stamped}")
    print(f"  Apple_HFS    : partition {p.idx}, {p.count} blocks, "
          f"status=0x{p.status:08x} {'WRITABLE' if writable else 'LOCKED'}")
    if not writable:
        sys.exit("VERIFY FAILED: partition is not writable -- the installer needs to write")
    print("  ready as an install target")


if __name__ == "__main__":
    main()
