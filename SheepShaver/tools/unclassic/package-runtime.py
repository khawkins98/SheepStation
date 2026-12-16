#!/usr/bin/env python3
"""Assemble a SHA-256-pinned UnClassic runtime .tar.gz matching unclassic_runtime.rs."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import os
import stat
import sys
import tarfile
from pathlib import Path

REQUIRED_FILES = [
    ("uc-supervisor", True),
    ("debian/appliance.qcow2", False),
    ("debian/vmlinuz", False),
    ("debian/initrd.img", False),
    ("debian/metadata.json", False),
]

OPTIONAL_ROOT_FILES = [
    ("uc-egress", True),
    ("uc-krun", True),
    ("UnClassic.dsk", False),
    ("debian/vmlinuz-16k", False),
    ("debian/initrd-16k.img", False),
    ("LICENSE", False),
    ("COPYING", False),
    ("NOTICE", False),
    ("README", False),
    ("README.txt", False),
]

ALLOWED_TREE_DIRS = ("qemu", "krun")


def _check_regular_no_symlink(path: Path) -> None:
    if not path.exists() and not path.is_symlink():
        raise FileNotFoundError(f"missing path: {path}")
    if path.is_symlink():
        raise ValueError(f"refusing symbolic link: {path}")
    if not path.is_file():
        raise ValueError(f"expected regular file: {path}")


def _validate_rel_archive_path(rel: str) -> None:
    if not rel or rel.startswith("/") or "\\" in rel:
        raise ValueError(f"unsafe archive path: {rel!r}")
    parts = rel.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise ValueError(f"unsafe path segment in {rel!r}")
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in rel):
        raise ValueError(f"control character in {rel!r}")


def _collect_tree(src_dir: Path, prefix: str, entries: dict[str, tuple[Path, bool]]) -> None:
    if src_dir.is_symlink():
        raise ValueError(f"refusing symlink directory: {src_dir}")
    if not src_dir.is_dir():
        raise ValueError(f"expected directory at {src_dir}")
    for root, dirs, files in os.walk(src_dir, followlinks=False):
        root_path = Path(root)
        for dname in sorted(dirs):
            dpath = root_path / dname
            if dpath.is_symlink():
                raise ValueError(f"refusing symlink directory: {dpath}")
        for fname in sorted(files):
            fpath = root_path / fname
            _check_regular_no_symlink(fpath)
            rel = f"{prefix}/{fpath.relative_to(src_dir).as_posix()}"
            _validate_rel_archive_path(rel)
            is_exec = rel.startswith("qemu/bin/") or os.access(fpath, os.X_OK)
            entries[rel] = (fpath, is_exec)


def collect_entries(
    kit: Path,
    qemu_dir: Path | None = None,
    krun_dir: Path | None = None,
    apps_disk: Path | None = None,
) -> list[tuple[str, Path, bool]]:
    if not kit.is_dir() or kit.is_symlink():
        raise ValueError(f"invalid --kit directory: {kit}")

    entries: dict[str, tuple[Path, bool]] = {}
    for rel, is_exec in REQUIRED_FILES:
        src = kit / rel
        _check_regular_no_symlink(src)
        entries[rel] = (src, is_exec)

    for rel, is_exec in OPTIONAL_ROOT_FILES:
        if rel == "UnClassic.dsk" and apps_disk is not None:
            continue
        src = kit / rel
        if src.is_symlink():
            raise ValueError(f"refusing symlink: {src}")
        if src.exists():
            _check_regular_no_symlink(src)
            entries[rel] = (src, is_exec)

    if apps_disk is not None:
        _check_regular_no_symlink(apps_disk)
        entries["UnClassic.dsk"] = (apps_disk, False)

    for tree_name, override in [("qemu", qemu_dir), ("krun", krun_dir)]:
        src_tree = override if override is not None else kit / tree_name
        if src_tree.exists() or src_tree.is_symlink():
            _collect_tree(src_tree, tree_name, entries)

    return [(rel, entries[rel][0], entries[rel][1]) for rel in sorted(entries)]


def build_runtime_archive(
    kit: Path,
    out_path: Path,
    qemu_dir: Path | None = None,
    krun_dir: Path | None = None,
    apps_disk: Path | None = None,
) -> dict[str, object]:
    entries = collect_entries(kit, qemu_dir=qemu_dir, krun_dir=krun_dir, apps_disk=apps_disk)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(out_path.suffix + ".tmp")

    # Fixed gzip filename and mtime guarantee identical bytes across rebuilds.
    with tmp_path.open("wb") as raw:
        with gzip.GzipFile(filename="", fileobj=raw, mode="wb", mtime=0) as gz:
            with tarfile.open(fileobj=gz, mode="w", format=tarfile.USTAR_FORMAT) as tf:
                added_dirs: set[str] = set()
                for rel, src, is_exec in entries:
                    parts = rel.split("/")[:-1]
                    cur = ""
                    for part in parts:
                        cur = f"{cur}/{part}" if cur else part
                        if cur not in added_dirs:
                            added_dirs.add(cur)
                            dinfo = tarfile.TarInfo(cur)
                            dinfo.type = tarfile.DIRTYPE
                            dinfo.mode = 0o755
                            dinfo.uid = 0
                            dinfo.gid = 0
                            dinfo.uname = ""
                            dinfo.gname = ""
                            dinfo.mtime = 0
                            tf.addfile(dinfo)
                    st = src.stat()
                    tinfo = tarfile.TarInfo(rel)
                    tinfo.type = tarfile.REGTYPE
                    tinfo.size = st.st_size
                    tinfo.mode = 0o755 if (is_exec or (st.st_mode & stat.S_IXUSR)) else 0o644
                    tinfo.uid = 0
                    tinfo.gid = 0
                    tinfo.uname = ""
                    tinfo.gname = ""
                    tinfo.mtime = 0
                    with src.open("rb") as fsrc:
                        tf.addfile(tinfo, fsrc)

    os.replace(tmp_path, out_path)
    h = hashlib.sha256()
    with out_path.open("rb") as f:
        while chunk := f.read(65536):
            h.update(chunk)
    return {
        "path": str(out_path),
        "sha256": h.hexdigest(),
        "bytes": out_path.stat().st_size,
        "entries": [rel for rel, _, _ in entries],
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build UnClassic runtime .tar.gz bundle.")
    ap.add_argument("--kit", required=True, type=Path, help="Staged UnClassic kit directory")
    ap.add_argument("--out", required=True, type=Path, help="Output .tar.gz archive path")
    ap.add_argument("--version", default="0.2.0", help="Runtime version string")
    ap.add_argument("--url", default="", help="HTTPS release URL for manifest output")
    ap.add_argument("--qemu-dir", type=Path, default=None, help="Optional qemu/ overlay dir")
    ap.add_argument("--krun-dir", type=Path, default=None, help="Optional krun/ overlay dir")
    ap.add_argument("--apps-disk", type=Path, default=None, help="Optional UnClassic.dsk path")
    ap.add_argument("--print-manifest", action="store_true", help="Print aarch64-macos manifest JSON")
    args = ap.parse_args(argv)

    result = build_runtime_archive(
        args.kit,
        args.out,
        qemu_dir=args.qemu_dir,
        krun_dir=args.krun_dir,
        apps_disk=args.apps_disk,
    )
    if args.print_manifest:
        stanza = {
            "version": args.version,
            "targets": {
                "aarch64-macos": {
                    "url": args.url,
                    "sha256": result["sha256"],
                    "bytes": result["bytes"],
                }
            },
        }
        print(json.dumps(stanza, indent=2))
    else:
        print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
