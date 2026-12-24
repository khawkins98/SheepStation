#!/usr/bin/env python3
"""ss-media-release.py -- name which launch inputs are Mac OS 9.2.2 media (#2642).

ss-slot-boot.sh calls this before boot, only when the resolved profile declares a 9.2.1
System (`[SYSV] osVersion=0x0921` in its own EXPECT=). It prints one line per input that is
9.2.2 media, and nothing for the rest:

    922<TAB>rom|media<TAB><path><TAB><evidence>

How an input is identified, cheapest first, read-only throughout:
  --rom PATH    the prefs `rom` file. Its exact bytes match the registered v02.28 ROM
                (`rom-newworld-922`, size + MD5 from assets.toml). v02.28 is the ROM only
                universal 9.2.2 media carries, so a v02.28 ROM is a 9.2.2 launch.
  --media PATH  a disk or ISO (NS_M18_ATA_IMAGE, NS_M18_ATAPI_IMAGE, prefs disk/cdrom).
                Its blessed System Folder holds a v02.28 ROM, by the same reader `sheep boot
                --system` binds its ROM with (sheeplib.rom_media). An installed 9.2.2 disk
                identifies this way even when the launch names an older ROM file (#2642 R4).

What this does NOT establish: that an input which prints nothing is NOT 9.2.2. A disk whose
System Folder is unblessed, a non-regular path such as /dev/fd/9, an unreadable image, or a
ROM outside the admitted set all print nothing. The guard therefore fails open, so a launch
it cannot classify still runs exactly as before. Plain terms: this catches the copied rigs
that boot an ordinary installed 9.2.2 disk on a 9.2.1 recipe; it is not a media firewall.

Exit status: 0 after classifying (hits or not), 2 on a usage error.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
from sheeplib import rom_media  # noqa: E402

V0228 = "v02.28"


def classify_rom(path: str) -> str | None:
    """Return evidence when `path` is the registered v02.28 ROM file, else None."""
    try:
        _, info = rom_media.identify_file(Path(path))
    except (rom_media.RomMediaError, OSError, ValueError):
        return None
    if info.get("family") != V0228:
        return None
    return f"rom-file family={V0228} asset={info.get('asset')} md5={info.get('md5')}"


def classify_media(path: str) -> str | None:
    """Return evidence when the blessed System Folder on `path` holds a v02.28 ROM."""
    try:
        _, info = rom_media.identify(Path(path))
    except (rom_media.RomMediaError, OSError, ValueError):
        return None
    if info.get("family") != V0228:
        return None
    where = info.get("catalog_path") or "blessed System Folder"
    return f"system-folder-rom family={V0228} asset={info.get('asset')} at {where}"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--rom", action="append", default=[], help="prefs rom file")
    parser.add_argument("--media", action="append", default=[], help="disk or ISO image")
    args = parser.parse_args(argv)
    for path in args.rom:
        if path and (evidence := classify_rom(path)):
            print(f"922\trom\t{path}\t{evidence}")
    for path in args.media:
        if path and (evidence := classify_media(path)):
            print(f"922\tmedia\t{path}\t{evidence}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
