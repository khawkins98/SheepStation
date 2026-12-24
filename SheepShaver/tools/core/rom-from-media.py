#!/usr/bin/env python3
"""rom-from-media.py -- read the Mac OS ROM out of Mac OS boot media (#388 Task-0).

INVESTIGATION PROTOTYPE, not yet wired into `sheep`. It answers #388's Q1 ("can we get the
ROM off the media the user already supplies?") and prints the identity evidence Task-0 needs.
The completed investigation is retained in closed issue #388 and its merged commits.

Deliberately narrow, matching sheeplib/media.py's own framing ("a file/partition adapter, not
an HFS implementation"): find one file, read one fork, read-only, never writes to the source.

  rom-from-media.py --media macos_921_ppc.iso --info
  rom-from-media.py --media macos_921_ppc.iso --out /tmp/rom.bin

WE FIND THE ROM THE WAY OPEN FIRMWARE DOES -- by Finder type/creator ('tbxi'/'chrp'), not by
the literal English name "System Folder:Mac OS ROM". A localized install ("Systemordner",
"Dossier Systeme") has the same type/creator and a completely different path.

⚠ HFS ONLY. Install CDs are HFS and work. A user's *installed* 9.2.x volume may be HFS+.
Both HFS+ shapes are detected up front and reported as such -- see _probe_filesystem(). That
gap is #388 S3 and is NOT solved here.
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
from sheeplib import hfs, media  # noqa: E402

ROM_TYPE, ROM_CREATOR = b"tbxi", b"chrp"
LEGACY_ROM_PATH = ("System Folder", "Mac OS ROM")   # tiebreak only, never the primary key

MDB_OFFSET = 1024          # HFS Master Directory Block, 1024 bytes into the partition
MDB_EMBED_SIG = 0x7C       # drEmbedSigWord -- 'H+' here means an HFS-WRAPPED HFS+ volume
HFS_SIG = b"BD"            # 0x4244 HFS      (supported here)
HFSPLUS_SIGS = (b"H+", b"HX")   # 0x482B / 0x4858 HFS+ / HFSX (not yet supported)

_HFSPLUS_REMEDY = (
    "  Install CDs are HFS and work; an INSTALLED Mac OS 9.2.x volume is often HFS+.\n"
    "  This is #388 S3 (needs an HFS+ catalog reader) -- not a bug in this tool.")


class RomFromMediaError(RuntimeError):
    """Actionable failure: the message names the remedy, per #355 doctor conventions."""


def _probe_filesystem(path: str):
    """Name the filesystem from raw bytes BEFORE media.inspect().

    Ordering matters. media.inspect() requires 'LK'+'BD' and so rejects a BARE HFS+ volume
    with a message about boot-block signatures that never mentions HFS+ -- measured, and
    exactly the wrong thing to show a user who brought their own installed disk. And a
    WRAPPED HFS+ volume is a valid HFS volume at the wrapper level, so it sails through
    every 'BD' check, a classic-HFS reader parses the near-empty wrapper, and lookup misses --
    producing a confident "this media has no ROM" for the most likely real-user input.
    Both are caught here instead.
    """
    with open(path, "rb") as f:
        blob = f.read(1 << 20)          # APM + any plausible first volume header

    offsets = [0]                        # bare volume
    for off in range(0, len(blob) - 512, 512):
        if blob[off:off + 2] == b"PM":   # APM entry -> candidate partition start
            try:
                offsets.append(struct.unpack(">I", blob[off + 8:off + 12])[0] * media.BS)
            except struct.error:
                pass

    for base in offsets:
        head = base + MDB_OFFSET
        with open(path, "rb") as f:
            f.seek(head)
            mdb = f.read(512)
        if len(mdb) < MDB_EMBED_SIG + 2:
            continue
        sig = mdb[:2]
        if sig in HFSPLUS_SIGS:
            raise RomFromMediaError(
                f"volume is HFS+/HFSX (signature {sig.decode('ascii', 'replace')!r}), which "
                f"the classic-HFS reader cannot read.\n{_HFSPLUS_REMEDY}")
        if sig == HFS_SIG and mdb[MDB_EMBED_SIG:MDB_EMBED_SIG + 2] in HFSPLUS_SIGS:
            raise RomFromMediaError(
                "volume is an HFS-WRAPPED HFS+ volume (HFS wrapper, drEmbedSigWord='H+').\n"
                "  The wrapper parses as valid HFS but holds no real files, so reading it\n"
                f"  would wrongly report 'no ROM on this media'.\n{_HFSPLUS_REMEDY}")
    return "hfs"


def _find_rom(vol):
    """Locate the ROM by Finder type/creator, the way the firmware does.

    Returns (entry, path_tuple, how). Falls back to the literal English path only as a
    tiebreak, never as the primary key -- see the module docstring.
    """
    matches = [(vol.path_of(entry), entry)
               for entry in vol.find_files(file_type=ROM_TYPE, creator=ROM_CREATOR)]
    if len(matches) == 1:
        return matches[0][1], matches[0][0], "type/creator"
    if len(matches) > 1:
        for path, entry in matches:                       # prefer the conventional location
            if tuple(x.lower() for x in path) == tuple(x.lower() for x in LEGACY_ROM_PATH):
                return entry, path, "type/creator + conventional path (multiple candidates)"
        paths = ", ".join(":".join(p) for p, _ in matches)
        raise RomFromMediaError(
            f"{len(matches)} files match type 'tbxi'/creator 'chrp' and none is at the\n"
            f"  conventional path: {paths}\n"
            "  Refusing to guess which ROM you meant -- pass the media that has exactly one.")
    raise RomFromMediaError(
        f"no file of type 'tbxi'/creator 'chrp' on volume.\n"
        "  Only NewWorld media carries a Mac OS ROM file. A volume can be perfectly bootable\n"
        "  and still not have one -- an OldWorld Mac OS 8.6 system boots from a hardware ROM,\n"
        "  so its System Folder has nothing to give here.")


def extract(media_path: str):
    """Return (rom_bytes, report dict). Reads only; never mutates the source image."""
    fs = _probe_filesystem(media_path)

    info = media.inspect(media_path)          # existing plumbing: finds the HFS partition
    start = info.hfs_start * media.BS
    end = start + info.hfs_blocks * media.BS
    with open(media_path, "rb") as f:
        vol = hfs.HfsVolume(f, base=start, size=end - start)
        node, rom_path, how = _find_rom(vol)
        extents = vol.fork_extents(node)       # DATA fork; resource fork stays untouched
        rom = vol.read_fork(node)

    extent_text = ", ".join(
        f"0x{extent.image_offset:x}+{extent.length}" for extent in extents)
    report = {
        "media": media_path,
        "media_kind": info.kind,
        "volume": info.volume,
        "filesystem": fs,
        "found_by": how,
        "rom_path": ":".join(rom_path),
        "type": bytes(node.ftype).decode("mac-roman", "replace"),
        "creator": bytes(node.creator).decode("mac-roman", "replace"),
        "data_len": len(rom),
        "rsrc_len": node.rlen,
        "md5": hashlib.md5(rom).hexdigest(),
        "extent_count": len(extents),
        "extents": extent_text,
        "contiguous_at": extents[0].image_offset if len(extents) == 1 else None,
    }
    return rom, report


def main(argv=None):
    ap = argparse.ArgumentParser(description="Read the Mac OS ROM from Mac OS boot media")
    ap.add_argument("--media", required=True, help="install ISO or bootable disk image")
    ap.add_argument("--out", help="write the ROM here (default: report only)")
    ap.add_argument("--force", action="store_true", help="overwrite --out if it exists")
    ap.add_argument("--info", action="store_true", help="print the identity report")
    args = ap.parse_args(argv)

    try:
        rom, report = extract(args.media)
    except (RomFromMediaError, hfs.HfsError, media.MediaError) as exc:
        print(f"rom-from-media: {exc}", file=sys.stderr)
        return 2

    if args.info or not args.out:
        width = max(len(k) for k in report)
        for key, value in report.items():
            if key == "contiguous_at" and value is None:
                value = "not a single run (fragmented, or a repeated leading block)"
            print(f"  {key:<{width}} : {value}")

    if args.out:
        out = Path(args.out)
        if out.exists() and not args.force:
            print(f"rom-from-media: {out} exists (pass --force to overwrite)", file=sys.stderr)
            return 2
        out.write_bytes(rom)
        print(f"wrote {len(rom)} bytes to {out}  (md5 {report['md5']})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
