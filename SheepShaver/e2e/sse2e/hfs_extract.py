"""Layer-1 read-only HFS+ file extraction for stopped private disk clones."""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
from pathlib import Path
import plistlib
import subprocess
import sys
from typing import Any

TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import ns_hfs_disk_receipt as hfsplus  # noqa: E402


@dataclass(frozen=True)
class ExtractedFile:
    """Structured receipt from extracting one file on a stopped HFS+ clone."""

    method: str
    path: str
    cnid: int | None
    data: bytes
    same_name_paths: tuple[str, ...]
    candidates: tuple[dict[str, Any], ...]
    sha256: str


def _matches_hdiutil_candidate(cand: Path, mp: Path, name: str, folder: str | None) -> bool:
    if not cand.is_file() or cand.name != name:
        return False
    if folder is None:
        return True
    rel = "/" + cand.relative_to(mp).as_posix()
    wanted = f"/{folder.strip('/')}/{name}" if folder.strip("/") else f"/{name}"
    return rel == wanted


def extract_file(
    image: Path | str,
    name: str,
    *,
    folder: str | None = None,
    require_nonempty: bool = True,
    allow_hdiutil_fallback: bool = False,
    candidate_suffix: str | None = None,
    out_path: Path | str | None = None,
    hdiutil_timeout: float = 60.0,
) -> ExtractedFile:
    """Read one file's data fork from a stopped HFS+ disk image (read-only).

    Never mounts writable media. Prefers ``ns_hfs_disk_receipt`` offline parsing
    and optionally falls back to ``/usr/bin/hdiutil attach -readonly`` when
    ``extentCoverage != "full"`` and ``allow_hdiutil_fallback=True``.
    """
    image_path = Path(image)
    need_hdiutil = False
    same_name_paths: tuple[str, ...] = ()
    candidates: tuple[dict[str, Any], ...] = ()

    reader = hfsplus.Reader(image_path)
    try:
        _part, volume, _rejected = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
        inv = volume.catalog_inventory()
        same_name = [i for i in inv if i.get("type") == "file" and i.get("name") == name]
        same_name_paths = tuple(sorted(i["path"] for i in same_name))

        if candidate_suffix is not None:
            cand_items = [
                i
                for i in inv
                if i.get("type") == "file" and i.get("name", "").lower().endswith(candidate_suffix.lower())
            ]
        else:
            cand_items = same_name
        candidates = tuple(
            {
                "path": i["path"],
                "size": i["dataFork"]["size"],
                "extents": i["dataFork"]["extentCoverage"],
            }
            for i in cand_items
        )

        if folder is not None:
            norm_folder = f"/{folder.strip('/')}" if folder.strip("/") else ""
            wanted = f"{norm_folder}/{name}"
            matches = [i for i in same_name if i["path"] == wanted]
        else:
            wanted = name
            matches = same_name

        if require_nonempty:
            matches = [i for i in matches if i["dataFork"]["size"] > 0]

        if len(matches) == 1:
            item = matches[0]
            fork = item["dataFork"]
            if fork["extentCoverage"] == "full":
                data = volume.read_fork(
                    hfsplus.Fork(
                        fork["size"],
                        fork["totalBlocks"],
                        [hfsplus.Extent(a, c) for a, c in fork["extents"]],
                    ),
                    f"HFS+ data fork ({name})",
                )
                if out_path is not None:
                    Path(out_path).write_bytes(data)
                return ExtractedFile(
                    method="hfsplus_offline",
                    path=item["path"],
                    cnid=item.get("cnid"),
                    data=data,
                    same_name_paths=same_name_paths,
                    candidates=candidates,
                    sha256=hashlib.sha256(data).hexdigest(),
                )
            if not allow_hdiutil_fallback:
                raise RuntimeError(
                    f"saved file {item['path']} needs extents-overflow records: UNMEASURED"
                )
            need_hdiutil = True
        elif len(matches) > 1:
            if candidate_suffix is not None:
                raise RuntimeError(
                    f"multiple {candidate_suffix} candidates found (found {len(matches)}): {list(candidates)}"
                )
            raise RuntimeError(
                f"expected exactly one HFS+ file {wanted!r} on the clone, "
                f"found {len(matches)} (same-name files: {list(same_name_paths)})"
            )
        else:
            if candidate_suffix is not None:
                raise RuntimeError(
                    f"no non-empty {candidate_suffix} file found on stopped clone "
                    f"(found 0); candidates={list(candidates)}"
                )
            raise RuntimeError(
                f"expected exactly one HFS+ file {wanted!r} on the clone, "
                f"found 0 (same-name files: {list(same_name_paths)})"
            )
    finally:
        reader.close()

    if not need_hdiutil:
        raise RuntimeError(f"unreachable extraction state for {name!r}")

    attach = subprocess.run(
        ["/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-plist", str(image_path)],
        capture_output=True,
        check=True,
        timeout=hdiutil_timeout,
    )
    plist = plistlib.loads(attach.stdout)
    mount_points = [
        Path(e["mount-point"])
        for e in plist.get("system-entities", [])
        if e.get("mount-point")
    ]
    devs = [e["dev-entry"] for e in plist.get("system-entities", []) if e.get("dev-entry")]
    try:
        found: list[Path] = []
        for mp in mount_points:
            for cand in mp.rglob("*"):
                if not _matches_hdiutil_candidate(cand, mp, name, folder):
                    continue
                if require_nonempty and cand.stat().st_size <= 0:
                    continue
                found.append(cand)
        if not found:
            raise RuntimeError(f"hdiutil mounted {mount_points} but {name!r} not found (found 0)")
        if len(found) > 1:
            raise RuntimeError(
                f"multiple candidates matched {name!r}: {[str(p) for p in found]}"
            )
        data = found[0].read_bytes()
        if out_path is not None:
            Path(out_path).write_bytes(data)
        return ExtractedFile(
            method="hdiutil_readonly",
            path=str(found[0]),
            cnid=None,
            data=data,
            same_name_paths=same_name_paths,
            candidates=candidates,
            sha256=hashlib.sha256(data).hexdigest(),
        )
    finally:
        if devs:
            subprocess.run(
                ["/usr/bin/hdiutil", "detach", devs[0], "-force"],
                capture_output=True,
                timeout=hdiutil_timeout,
            )


def extract_saved_file(
    image: Path | str,
    name: str,
    *,
    folder: str = "/Desktop Folder",
) -> tuple[str, int, bytes, list[str]]:
    """Read one folder-scoped file (allowing 0-byte forks) returning ``(path, cnid, data, paths)``."""
    res = extract_file(
        image,
        name,
        folder=folder,
        require_nonempty=False,
        allow_hdiutil_fallback=False,
    )
    return res.path, int(res.cnid or 0), res.data, list(res.same_name_paths)


def extract_unique_data_file(
    image: Path | str,
    name: str,
) -> tuple[str, bytes, list[str]]:
    """Read the unique non-empty data fork named ``name``, returning ``(path, data, paths)``."""
    res = extract_file(
        image,
        name,
        folder=None,
        require_nonempty=True,
        allow_hdiutil_fallback=False,
    )
    return res.path, res.data, list(res.same_name_paths)


def extract_to_path(
    image: Path | str,
    out_path: Path | str,
    *,
    target_name: str,
    candidate_suffix: str | None = None,
    allow_hdiutil_fallback: bool = True,
    hdiutil_timeout: float = 60.0,
) -> dict[str, Any]:
    """Extract a non-empty file to ``out_path`` and return a JSON-serializable receipt dict."""
    res = extract_file(
        image,
        target_name,
        folder=None,
        require_nonempty=True,
        allow_hdiutil_fallback=allow_hdiutil_fallback,
        candidate_suffix=candidate_suffix,
        out_path=out_path,
        hdiutil_timeout=hdiutil_timeout,
    )
    out: dict[str, Any] = {
        "method": res.method,
        "guest_path": res.path,
        "candidates": list(res.candidates),
        "bytes": len(res.data),
        "sha256": res.sha256,
    }
    if candidate_suffix is not None and candidate_suffix.lower() == ".mp3":
        out["mp3_candidates"] = list(res.candidates)
    return out
