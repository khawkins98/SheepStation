#!/usr/bin/env python3
"""Build a writable APM-wrapped UnClassic.dsk HFS exchange disk from a build dir."""

from __future__ import annotations

import argparse
import io
import os
from pathlib import Path
import shutil
import subprocess as sp
import struct
import sys
import tempfile

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

sys.path.insert(0, str(Path(__file__).resolve().parent / "applications/mac"))
import unclassic_art  # noqa: E402
import apm  # noqa: E402
import ata_driver  # noqa: E402
from sheeplib import hfs  # noqa: E402


def _macbinary_crc16(header_124: bytes) -> int:
    crc = 0
    for byte in header_124:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def apply_macbinary_icon_flags(data: bytes) -> bytes:
    """Set MacBinary II Finder icon/bundle flags from a Retro68 binary's resource fork."""
    if len(data) < 128:
        return data
    dlen = int.from_bytes(data[83:87], "big")
    rlen = int.from_bytes(data[87:91], "big")
    rsrc_off = 128 + ((dlen + 127) // 128) * 128
    if rlen < 16 or rsrc_off + rlen > len(data):
        return data

    map_off = int.from_bytes(data[rsrc_off + 4:rsrc_off + 8], "big")
    map_len = int.from_bytes(data[rsrc_off + 12:rsrc_off + 16], "big")
    if map_off < 16 or map_len < 30 or map_off + map_len > rlen:
        return data

    map_abs = rsrc_off + map_off
    map_end = map_abs + map_len
    type_list_rel = int.from_bytes(data[map_abs + 24:map_abs + 26], "big")
    tlist = map_abs + type_list_rel
    if type_list_rel < 28 or tlist + 2 > map_end:
        return data

    num_types = (int.from_bytes(data[tlist:tlist + 2], "big") + 1) & 0xFFFF
    if tlist + 2 + num_types * 8 > map_end:
        return data

    has_bundle = False
    has_custom_icon = False
    for i in range(num_types):
        entry = tlist + 2 + i * 8
        rtype = data[entry:entry + 4]
        count = int.from_bytes(data[entry + 4:entry + 6], "big") + 1
        ref_rel = int.from_bytes(data[entry + 6:entry + 8], "big")
        refs = tlist + ref_rel
        if refs + count * 12 > map_end:
            continue
        if rtype == b"BNDL" and count >= 1:
            has_bundle = True
        elif rtype == b"ICN#":
            for j in range(count):
                res_id = int.from_bytes(data[refs + j * 12:refs + j * 12 + 2], "big", signed=True)
                if res_id == -16455:
                    has_custom_icon = True
                    break

    if not (has_bundle or has_custom_icon):
        return data

    hdr = bytearray(data[:128])
    if has_custom_icon:
        hdr[73] |= 0x04  # kHasCustomIcon (0x0400)
    if has_bundle:
        hdr[73] |= 0x20  # kHasBundle (0x2000)
    hdr[122], hdr[123] = 129, 129
    hdr[124:126] = _macbinary_crc16(bytes(hdr[:124])).to_bytes(2, "big")
    return bytes(hdr) + data[128:]


def mark_volume_icon(raw: bytearray) -> None:
    """Set kHasCustomIcon only on the newly formatted UnClassic root."""
    # The first key in a fresh hfsutils catalog is the volume directory.
    # Require the header and first leaf in the first extent before editing.
    def word(offset):
        return struct.unpack_from(">H", raw, offset)[0]

    def longword(offset):
        return struct.unpack_from(">I", raw, offset)[0]

    block = longword(1024 + 20)
    tree = word(1024 + 28) * 512 + word(1024 + 150) * block
    leaf = longword(tree + 24)
    if (raw[1024:1026] != b"BD" or word(tree + 32) != 512 or not leaf
            or (leaf + 1) * 512 > word(1024 + 152) * block):
        raise ValueError("Unexpected UnClassic catalog layout")
    start = tree + leaf * 512
    key = start + word(start + 510)
    record = key + ((raw[key] + 2) & ~1)
    if (raw[start + 8] != 255 or key != start + 14 or record + 32 > start + 510
            or longword(key + 2) != 1 or raw[key + 6:key + 16] != b"\x09UnClassic"
            or word(record) != 256 or longword(record + 6) != 2):
        raise ValueError("Cannot identify the UnClassic root directory")
    raw[record + 30] |= 0x04


def build_apps_disk(build_dir: Path, out_path: Path, *, size_mb: int = 32) -> dict[str, object]:
    if size_mb < 4:
        raise ValueError(f"size_mb must be >= 4, got {size_mb}")
    sc_bin = build_dir / "build" / "SoftwareCenter.bin"
    ua_bin = build_dir / "build" / "UnclassicApp.bin"
    for req in (sc_bin, ua_bin):
        if not req.is_file():
            raise FileNotFoundError(f"Missing required Mac binary: {req}")

    for tool in ("hformat", "hmount", "hcopy", "hattrib", "humount"):
        if not shutil.which(tool):
            raise FileNotFoundError(f"Missing required hfsutils tool on PATH: {tool}")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="uc-apps-dsk-") as td_raw:
        td = Path(td_raw)
        raw_hfs = td / "unclassic-raw.hfs"
        sc_staged = td / "SoftwareCenter.bin"
        sc_staged.write_bytes(apply_macbinary_icon_flags(sc_bin.read_bytes()))
        icon = td / "Volume.bin"
        icon.write_bytes(unclassic_art.binary("disc"))
        with raw_hfs.open("wb") as f:
            f.truncate(size_mb * 1024 * 1024)

        env = os.environ.copy()
        env["HOME"] = str(td)

        sp.run(["hformat", "-l", "UnClassic", str(raw_hfs)], check=True, env=env, capture_output=True)
        sp.run(["hmount", str(raw_hfs)], check=True, env=env, capture_output=True)
        try:
            sp.run(
                ["hcopy", "-m", str(sc_staged), ":Software Center"],
                check=True,
                env=env,
                capture_output=True,
            )
            sp.run(
                ["hcopy", "-m", str(ua_bin), ":UnclassicApp.bin"],
                check=True,
                env=env,
                capture_output=True,
            )
            sp.run(
                ["hattrib", "+i", ":UnclassicApp.bin"],
                check=True,
                env=env,
                capture_output=True,
            )
            sp.run(["hcopy", "-m", str(icon), ":Icon\r"], check=True, env=env, capture_output=True)
            sp.run(["hattrib", "+i", ":Icon\r"], check=True, env=env, capture_output=True)
        finally:
            sp.run(["humount"], check=True, env=env, capture_output=True)

        raw = bytearray(raw_hfs.read_bytes())
        mark_volume_icon(raw)
        # `apm.wrap_hfs_with_driver` requires 'LK' boot-block signature on block 0.
        raw[0:2] = b"LK"
        disk = apm.wrap_hfs_with_driver(
            bytes(raw),
            ata_driver.driver_image(),
            writable=True,
            name="UnClassic",
        )

    _, parts = apm.parse(disk)
    hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
    if not hfs_parts or not hfs_parts[0].writable:
        raise RuntimeError(f"UnClassic.dsk APM verification failed: {parts}")

    vol = hfs.HfsVolume(io.BytesIO(disk), base=hfs_parts[0].start * 512)
    by_name = {r.name: r for r in vol.catalog_records()[0] if r.parent == 2}
    badge = by_name.get("Icon\r")
    expected = unclassic_art.binary("disc")
    if (not badge or not badge.fd_flags & 0x4000 or badge.ftype != b"icon"
            or badge.creator != b"MACS" or not badge.rlen
            or vol.read_fork(badge, resource=True) != expected[128:128 + int.from_bytes(expected[87:91], "big")]):
        raise RuntimeError("UnClassic volume icon verification failed")
    sc = by_name.get("Software Center")
    ua = by_name.get("UnclassicApp.bin")
    if (not sc or sc.ftype != b"APPL" or sc.creator != b"UcSc"
            or sc.dlen == 0 or sc.rlen == 0):
        raise RuntimeError(f"UnClassic.dsk Software Center verification failed: {sc}")
    if (not ua or ua.ftype != b"APPL" or ua.creator != b"UcAp"
            or not (ua.fd_flags & 0x4000) or ua.dlen == 0 or ua.rlen == 0):
        raise RuntimeError(f"UnClassic.dsk UnclassicApp.bin verification failed: {ua}")

    tmp_out = out_path.with_suffix(out_path.suffix + ".tmp")
    tmp_out.write_bytes(disk)
    os.replace(tmp_out, out_path)

    return {
        "out": str(out_path),
        "bytes": len(disk),
        "volume": "UnClassic",
        "hfs_blocks": hfs_parts[0].count,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build UnClassic.dsk from Retro68 build artifacts.")
    ap.add_argument("--build", required=True, type=Path, help="Build dir passed to applications/build.sh")
    ap.add_argument("--out", required=True, type=Path, help="Output UnClassic.dsk path")
    ap.add_argument("--size-mb", type=int, default=32, help="HFS payload size in MiB (default: 32)")
    args = ap.parse_args(argv)

    info = build_apps_disk(args.build, args.out, size_mb=args.size_mb)
    print(
        f"BUILT APPS DISK: {info['out']} bytes={info['bytes']} "
        f"hfs_blocks={info['hfs_blocks']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
