#!/usr/bin/env python3
"""Prepare private Mac OS 9 media for the Quake III Arena demo benchmark."""

import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

from sse2e.disk import copy_pristine

DEMO_SHA256 = "b30063f6e1c3c715f2e6d3e9cdefb3942f0c573fcc33a1a66a20dbe9326be831"
INSTALLER = "Quake 3 Demo Install"
VOLUME = "Quake3 Setup"


def build_disc(blob: bytes, disc: Path) -> None:
    header = blob[:128]
    data_size = int.from_bytes(header[83:87], "big")
    resource_size = int.from_bytes(header[87:91], "big")
    resource_offset = 128 + (data_size + 127) // 128 * 128
    with tempfile.TemporaryDirectory(prefix="quake3-demo-") as temp:
        stage = Path(temp)
        app = stage / INSTALLER
        app.write_bytes(blob[128:128 + data_size])
        # Finder needs both the installer executable's resource fork and its
        # APPL/VIS3 type/creator to recognize this MacBinary-wrapped application.
        with open(f"{app}/..namedfork/rsrc", "wb") as fork:
            fork.write(blob[resource_offset:resource_offset + resource_size])
        finder_info = header[65:73] + bytes(24)
        subprocess.run(["xattr", "-wx", "com.apple.FinderInfo", finder_info.hex(), app], check=True)
        subprocess.run([
            "hdiutil", "create", "-fs", "HFS+", "-layout", "SPUD", "-volname", VOLUME,
            "-srcfolder", stage, "-format", "UDTO", disc,
        ], check=True)
    with disc.open("r+b") as image:
        image.seek(0, 2)
        size = image.tell()
        padding = -size % 2048
        image.write(bytes(padding))
        # ATAPI needs 2048-byte sectors. Keep the Driver Descriptor Map's
        # 512-byte block count consistent with the final padded image length.
        image.seek(4)
        image.write(((size + padding) // 512).to_bytes(4, "big"))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True, help="Existing ATI games disk")
    parser.add_argument("--demo", type=Path, required=True, help="Classic Mac v1.11 MacBinary installer")
    parser.add_argument("--output", type=Path, required=True, help="New directory for the private fixture")
    args = parser.parse_args()
    blob = args.demo.read_bytes()
    if hashlib.sha256(blob).hexdigest() != DEMO_SHA256:
        parser.error("--demo does not match the classic Mac Quake III Arena v1.11 demo")
    source = args.system.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir()
    system = copy_pristine(source, output).rename(output / "quake3-system.dsk")
    system.chmod(0o600)
    disc = output / "quake3-setup.cdr"
    build_disc(blob, disc)
    print(f"Private system: {system}\nInstaller disc: {disc}")


if __name__ == "__main__":
    main()
