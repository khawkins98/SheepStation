"""Measured HFS catalog evidence for the #381 NewWorld persistence lifecycle."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from . import bootvol


@dataclass(frozen=True)
class PersistedFile:
    volume: str
    path: tuple[str, ...]
    cnid: int
    data: bytes


def catalog_path(files, folders, target_name: str) -> tuple[object, tuple[str, ...]]:
    """Resolve one exact file name to its HFS colon path; ambiguity fails closed."""
    matches = [record for record in files if record.name == target_name]
    if len(matches) != 1:
        raise ValueError(
            f"expected exactly one HFS file named {target_name!r}, found {len(matches)}")
    record = matches[0]
    by_id = {folder.dirid: folder for folder in folders}
    names = [record.name]
    parent = record.parent
    seen: set[int] = set()
    while parent in by_id:
        if parent in seen:
            raise ValueError(f"cycle in HFS catalog ancestry at CNID {parent}")
        seen.add(parent)
        folder = by_id[parent]
        names.append(folder.name)
        parent = folder.parent
    names.reverse()
    return record, tuple(names)


def read_persisted_file(image: Path, target_name: str) -> PersistedFile:
    """Read one uniquely named file across every HFS partition without mounting the image."""
    with image.open("rb") as source:
        block0 = source.read(512)
        image_type = bootvol.identify_block0(block0)
        bases = [0]
        if image_type == "apm":
            bases = []
            source.seek(512)
            first = source.read(512)
            map_count = bootvol.u32(first, 4)
            for index in range(1, map_count + 1):
                source.seek(index * 512)
                entry = source.read(512)
                if len(entry) < 80 or bootvol.u16(entry, 0) != bootvol.PM_SIG:
                    break
                if entry[48:80].split(b"\0", 1)[0] == b"Apple_HFS":
                    bases.append(bootvol.u32(entry, 8) * 512)
        matches = []
        for base in bases:
            try:
                volume = bootvol.HfsVolume(source, base)
                files, folders = volume.catalog_records()
            except (ValueError, IndexError):
                continue
            for record in files:
                if record.name == target_name:
                    _, path = catalog_path(files, folders, target_name)
                    if not path or path[0] != volume.volname:
                        path = (volume.volname,) + path
                    matches.append((volume, record, path))
        if len(matches) != 1:
            raise ValueError(
                f"expected exactly one HFS file named {target_name!r}, found {len(matches)}")
        volume, record, path = matches[0]
        # read_fork now takes the catalog record and derives cnid/fork/extents/size itself;
        # the old positional form (cnid, DATA_FORK, dext, dlen) is exactly what it computes.
        data = volume.read_fork(record)
        return PersistedFile(volume=volume.volname, path=path, cnid=record.cnid, data=data)


def finder_navigation(path: tuple[str, ...], volume_name: str) -> tuple[str, ...]:
    """Return folder/file names to open after Finder has opened the named volume."""
    if not path or path[-1] == volume_name:
        raise ValueError("persisted file path is incomplete")
    if path[0] == volume_name:
        return path[1:]
    # Some HFS catalogs omit the root folder record. The caller already selects the mounted
    # volume, so a path beginning below it is equally navigable.
    return path
