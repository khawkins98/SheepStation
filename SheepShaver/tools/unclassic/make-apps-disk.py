#!/usr/bin/env python3
"""Build a writable APM-wrapped UnClassic.dsk HFS exchange disk from a build dir."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import apm  # noqa: E402
import ata_driver  # noqa: E402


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
        with raw_hfs.open("wb") as f:
            f.truncate(size_mb * 1024 * 1024)

        env = os.environ.copy()
        env["HOME"] = str(td)

        sp.run(["hformat", "-l", "UnClassic", str(raw_hfs)], check=True, env=env, capture_output=True)
        sp.run(["hmount", str(raw_hfs)], check=True, env=env, capture_output=True)
        try:
            sp.run(
                ["hcopy", "-m", str(sc_bin), ":Software Center"],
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
        finally:
            sp.run(["humount"], check=True, env=env, capture_output=True)

        raw = bytearray(raw_hfs.read_bytes())
        # `apm.wrap_hfs_with_driver` requires 'LK' boot-block signature on block 0.
        raw[0:2] = b"LK"
        disk = apm.wrap_hfs_with_driver(
            bytes(raw),
            ata_driver.driver_image(),
            writable=True,
            name="UnClassic",
        )

    tmp_out = out_path.with_suffix(out_path.suffix + ".tmp")
    tmp_out.write_bytes(disk)
    os.replace(tmp_out, out_path)

    _, parts = apm.parse(disk)
    hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
    if not hfs_parts or not hfs_parts[0].writable:
        raise RuntimeError(f"UnClassic.dsk APM verification failed: {parts}")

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
