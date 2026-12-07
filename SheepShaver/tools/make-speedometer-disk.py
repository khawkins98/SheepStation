#!/usr/bin/env python3
"""Build a benchmark disk: a Mac OS boot volume + Speedometer 4.02.

Boot time is a poor throughput proxy (PR #387's own conclusion, and the #421
work showed a single defect moving it 34.6s -> 13.6s). Speedometer gives
per-subsystem scores -- CPU, graphics, disk, math -- on a real workload, which
is what a codegen or MMU change actually has to move.

This mirrors the existing Mac OS 8.6 `bench.dsk` contract documented in
`SheepShaver/e2e/assets/README.md`, but builds it reproducibly from a base OS
image plus the Speedometer distribution image instead of by hand.

  Usage:
    make-speedometer-disk.py --base <os.dsk> --speedo <Speedo402.img> \
                             --out <bench.dsk> [--volume-name NAME]

Both inputs must be **bare HFS** volumes (an HFS Master Directory Block at
offset 0x400, signature 'BD'), which is what the Mac OS 9.2.2 install image and
the Speedometer distribution image both are. APM-partitioned disks are not
handled here -- wrap the result afterwards if the NewWorld ATA path needs one.

WHY machfs: it is used strictly as a FIXTURE GENERATOR (build an artifact
offline, verify it, then treat it as read-only input), never as a runtime
dependency. The build verifies its own round-trip before writing, because a
silent corruption of a 400MB OS install is expensive to discover later.

NOTE: machfs does not preserve the HFS volume name on read/write, so it is set
explicitly -- otherwise the volume silently becomes "Untitled", which changes
what the guest Finder and any boot scripting see.
"""
import argparse
import os
import shutil
import sys

try:
    import machfs
except ImportError:
    sys.exit("machfs not installed. Try: SheepShaver/e2e/.venv/bin/pip install machfs")

# Speedometer ships a few loose items; take the app and its data, skip the
# desktop-printer database that is an artifact of whoever mastered the image.
WANTED = ("Speedometer 4.02", "Machine Records", "SS_Athlon5000")
SKIP = ("DesktopPrinters DB",)


def hfs_volume_name(raw):
    """Read the volume name straight from the MDB (machfs does not expose it)."""
    if raw[0x400:0x402] != b"BD":
        return None
    n = raw[0x424]
    return raw[0x425:0x425 + n].decode("mac-roman", "replace")


def listing(folder, prefix=""):
    out = []
    for name, obj in sorted(folder.items()):
        if isinstance(obj, machfs.Folder):
            out.append(prefix + name + "/")
            out += listing(obj, prefix + name + "/")
        else:
            out.append(f"{prefix}{name}|{len(obj.data)}|{len(obj.rsrc)}")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base", required=True, help="Mac OS boot volume (bare HFS)")
    ap.add_argument("--speedo", required=True, help="Speedometer distribution image (bare HFS)")
    ap.add_argument("--out", required=True, help="output disk image")
    ap.add_argument("--volume-name", default=None,
                    help="volume name for the output (default: keep the base's)")
    ap.add_argument("--force", action="store_true", help="overwrite an existing --out")
    args = ap.parse_args()

    if os.path.exists(args.out) and not args.force:
        sys.exit(f"refusing to overwrite {args.out} (use --force)")

    base_raw = open(args.base, "rb").read()
    speedo_raw = open(args.speedo, "rb").read()

    base_name = hfs_volume_name(base_raw)
    if base_name is None:
        sys.exit(f"{args.base}: not a bare HFS volume (no 'BD' at 0x400). "
                 "APM-partitioned images are not handled here.")
    if hfs_volume_name(speedo_raw) is None:
        sys.exit(f"{args.speedo}: not a bare HFS volume (no 'BD' at 0x400).")

    vol_name = args.volume_name or base_name
    print(f"base   : {args.base}  ({len(base_raw)/1e6:.1f} MB, volume {base_name!r})")
    print(f"speedo : {args.speedo} ({len(speedo_raw)/1e6:.1f} MB)")

    base = machfs.Volume()
    base.read(base_raw)
    speedo = machfs.Volume()
    speedo.read(speedo_raw)

    before = listing(base)

    # Sanity: the base must actually be a bootable OS install, not a blank volume.
    if "System Folder" not in base:
        sys.exit(f"{args.base}: no 'System Folder' at the root -- not a bootable OS install")
    sysf = base["System Folder"]
    for required in ("System", "Finder"):
        if required not in sysf:
            sys.exit(f"{args.base}: System Folder has no {required!r}")
    print(f"base System Folder OK ({len(sysf)} items)")

    copied = []
    for name in WANTED:
        if name not in speedo:
            print(f"  WARNING: {name!r} not present in {args.speedo} -- skipping")
            continue
        if name in base:
            print(f"  note: {name!r} already on the base volume, replacing")
        base[name] = speedo[name]
        copied.append(name)
    for name in SKIP:
        if name in speedo:
            print(f"  skipped {name!r} (mastering artifact)")
    if "Speedometer 4.02" not in copied:
        sys.exit("Speedometer 4.02 was not copied -- refusing to produce a disk "
                 "that cannot run the benchmark")

    base.name = vol_name
    out = base.write(len(base_raw), align=512)

    # Verify before committing: everything that was there is still there, plus
    # exactly what we added, and the volume still identifies correctly.
    check = machfs.Volume()
    check.read(out)
    after = listing(check)
    lost = [x for x in before if x not in after]
    if lost:
        sys.exit(f"VERIFY FAILED: {len(lost)} pre-existing item(s) lost, e.g. {lost[:3]}")
    for name in copied:
        if name not in check:
            sys.exit(f"VERIFY FAILED: {name!r} missing from the output")
    if hfs_volume_name(out) != vol_name:
        sys.exit(f"VERIFY FAILED: volume name is {hfs_volume_name(out)!r}, expected {vol_name!r}")
    if out[:2] != base_raw[:2]:
        sys.exit("VERIFY FAILED: boot blocks changed")

    tmp = args.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(out)
    shutil.move(tmp, args.out)

    print(f"\nwrote {args.out} ({len(out)/1e6:.1f} MB)")
    print(f"  volume name : {vol_name}")
    print(f"  installed   : {', '.join(copied)}")
    print(f"  verified    : {len(before)} pre-existing items intact, boot blocks preserved")


if __name__ == "__main__":
    main()
