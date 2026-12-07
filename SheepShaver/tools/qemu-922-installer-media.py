#!/usr/bin/env python3
"""Prepare a private 9.2.2 installer CD with the golden arm's v02.27 ROM.

The source ISO and ROM are never mounted for writing.  The output is a new
copy-on-write file in the QEMU run directory; a read-back of its System Folder
ROM must match the pinned input before the rig may launch a guest.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ISO_SHA256 = "ba65d1ec2d6a3892233fabb555ca4ede7ff02156e5c671117d5a5d5ed440189d"
ROM_SHA256 = "281d53dcbb1037e4b0aac7592604877e1553708488c84f3f9f691986a396a9e8"
TARGET_BYTES = 4 * 1024**3


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def identity(path: Path, expected_sha: str) -> dict[str, object]:
    resolved = path.resolve(strict=True)
    if not resolved.is_file():
        raise ValueError(f"not a regular file: {path}")
    actual_sha = digest(resolved)
    if actual_sha != expected_sha:
        raise ValueError(f"media identity mismatch: {path}: expected={expected_sha} actual={actual_sha}")
    stat = resolved.stat()
    return {"path": str(resolved), "size": stat.st_size,
            "devIno": f"{stat.st_dev}:{stat.st_ino}", "sha256": actual_sha}


def macbinary_rom(source: Path, target: Path) -> None:
    data = source.read_bytes()
    header = bytearray(128)
    name = b"Mac OS ROM"
    header[1] = len(name)
    header[2:2 + len(name)] = name
    header[65:69] = b"tbxi"
    header[69:73] = b"chrp"
    struct.pack_into(">I", header, 83, len(data))
    mac_time = int(source.stat().st_mtime) + 2082844800
    struct.pack_into(">I", header, 91, mac_time)
    struct.pack_into(">I", header, 95, mac_time)
    header[122] = header[123] = 129
    crc = 0
    for value in header[:124]:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    struct.pack_into(">H", header, 124, crc)
    target.write_bytes(bytes(header) + data + b"\0" * (-len(data) % 128))


def prepare(iso: Path, rom: Path, target_source: Path, out: Path,
            *, build: bool) -> dict[str, object]:
    source = identity(iso, ISO_SHA256)
    rom_identity = identity(rom, ROM_SHA256)
    target = target_source.resolve(strict=True)
    if not target.is_file() or target.stat().st_size != TARGET_BYTES:
        raise ValueError(f"installer target source must be a regular {TARGET_BYTES}-byte file")
    if target == Path(source["path"]) or target == Path(rom_identity["path"]):
        raise ValueError("installer target source aliases a read-only input")
    target_stat = target.stat()
    plan = {"schema": "qemu-922-installer-media/1", "phase": "plan",
            "sourceIso": source, "sourceRom": rom_identity,
            "targetSource": {"path": str(target), "size": target_stat.st_size,
                             "devIno": f"{target_stat.st_dev}:{target_stat.st_ino}"},
            "guestRamMiB": 256, "rigInput": "none",
            "uiAutomation": "unavailable-pending-visual-calibration"}
    if not build:
        return plan
    if out.exists() or out.is_symlink():
        raise ValueError(f"private installer CD already exists: {out}")
    if out.parent.resolve() == Path(source["path"]).parent:
        raise ValueError("private installer CD must not be placed beside the source ISO")
    for tool in ("cp", "hmount", "hdel", "hcopy", "humount"):
        if shutil.which(tool) is None:
            raise ValueError(f"required media tool is unavailable: {tool}")
    # The only writable ISO is a new COW clone.  No fallback to a whole-file
    # copy: a failed clone must not silently consume the guest-run time budget.
    subprocess.run(["cp", "-c", "-n", str(source["path"]), str(out)], check=True)
    macbin = out.with_suffix(".rom.macbin")
    extracted = out.with_suffix(".rom.readback")
    mounted = False
    try:
        macbinary_rom(Path(rom_identity["path"]), macbin)
        subprocess.run(["hmount", str(out), "1"], check=True,
                       stdout=subprocess.DEVNULL)
        mounted = True
        # The source layout must carry the System Folder ROM being replaced.
        # A missing entry is a media mismatch, not permission to add one.
        subprocess.run(["hdel", ":System Folder:Mac OS ROM"], check=True)
        subprocess.run(["hcopy", "-m", str(macbin), ":System Folder:Mac OS ROM"], check=True)
        subprocess.run(["hcopy", "-r", ":System Folder:Mac OS ROM", str(extracted)], check=True)
        if digest(extracted) != ROM_SHA256:
            raise ValueError("private CD ROM read-back differs from pinned v02.27 ROM")
    finally:
        if mounted:
            subprocess.run(["humount"], check=True, stdout=subprocess.DEVNULL)
        macbin.unlink(missing_ok=True)
        extracted.unlink(missing_ok=True)
    if identity(iso, ISO_SHA256) != source or identity(rom, ROM_SHA256) != rom_identity:
        raise ValueError("source ISO or ROM changed while preparing private CD")
    stat = out.stat()
    plan.update(phase="prepared", privateCd={
        "path": str(out.resolve()), "size": stat.st_size,
        "devIno": f"{stat.st_dev}:{stat.st_ino}", "sha256": digest(out),
        "romReadbackSha256": ROM_SHA256})
    return plan


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-iso", type=Path, required=True)
    parser.add_argument("--rom", type=Path, required=True)
    parser.add_argument("--target-source", type=Path, required=True)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--receipt", type=Path)
    args = parser.parse_args()
    if bool(args.out) != bool(args.receipt):
        parser.error("--out and --receipt must be supplied together for preparation")
    try:
        plan = prepare(args.source_iso, args.rom, args.target_source,
                       args.out or Path("/nonexistent"), build=bool(args.out))
        if args.receipt:
            args.receipt.write_text(json.dumps(plan, indent=2) + "\n")
        else:
            print(json.dumps(plan, indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"ERROR: 9.2.2 media admission refused: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
