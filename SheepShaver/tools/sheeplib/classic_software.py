"""Prepare the Guest Tools Classic Software folder on a macOS host."""

from __future__ import annotations

import argparse
import ctypes
import os
import shutil
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

from . import catalog, software_stage

INDEX_NAME = "Classic Software Index"
INDEX_HEADER = "SHEEPSTATION-CLASSIC-SOFTWARE/1"
RENAME_EXCL = 0x00000004  # Darwin <sys/stdio.h>


@dataclass(frozen=True)
class Package:
    title: str
    credit: str
    description: str
    url: str
    sha256: str
    folder: str
    app: str
    finder_identity: bytes
    support: tuple[str, ...]


# The pin and exact package layout apply to each publisher download. The
# Macintosh Garden catalogue continues to use its existing link-out policy.
PACKAGES = (
    Package(
        title="GraphicConverter 5.9.5",
        credit="Lemke Software",
        description="Browse, edit, and convert images in Classic Mac OS.",
        url="https://www.lemkesoft.org/files/old_gc/gc595usclassic.sit",
        sha256="56005c56bfb01fd24ef0e67a9364f983c7380c89c567d81e8e9c10cebb1ff6a5",
        folder="GraphicConverter US Classic",
        app="GraphicConverter Classic",
        finder_identity=b"APPLGKON",
        # TWAIN Support contains an installer and system components. Keep the
        # standalone editor, image effects, documentation, and folder icon.
        support=("Edges", "GC_Users_Guide.pdf", "Hagens GC Manual (Demo).pdf",
                 "History.txt", "Icon\r", "Shortcuts E.pdf", "Troubleshooting.pdf"),
    ),
    Package(
        title="Audion 3.0.2",
        credit="Panic",
        description="Play audio CDs, MP3s, and other audio files.",
        url="https://download.panic.com/audion/Audion%203.0.2%209.sit.bin",
        sha256="8e17da25a8e43372b074659392d12a050f61e9a3407e5aaa8d6e6a682e037264",
        folder="Audion 3.0.2a 9",
        app="Audion 3",
        finder_identity=b"APPLAudn",
        # Goodies contains optional executables outside the player itself.
        support=("About Audion", "Audion Help", "Faces", "Playlists", "Plug-Ins", "help"),
    ),
)


def _prepare_package(package: Package, work: Path, payload: Path) -> None:
    archive = work / package.url.rsplit("/", 1)[-1]
    try:
        catalog._download(package.url, archive)
    except Exception as exc:
        raise catalog.CatalogError(f"{package.title}: download failed: {exc}") from exc
    measured = catalog._sha256_file(archive)
    if measured != package.sha256:
        raise catalog.CatalogError(
            f"{package.title}: checksum mismatch (expected {package.sha256}, got {measured})")

    extracted = work / "extracted"
    extracted.mkdir()
    folder = software_stage._unpack(archive, extracted)
    if folder != extracted / package.folder or folder.is_symlink():
        raise software_stage.StageError(f"{package.title}: unexpected archive layout")
    app = folder / package.app
    keep = {package.app, *package.support}
    entries = list(software_stage._walk_tree(folder))
    if missing := keep - {path.name for path, _ in entries if path.parent == folder}:
        raise software_stage.StageError(
            f"{package.title}: missing package entries: {', '.join(sorted(missing))}")
    if (not app.is_file()
            or software_stage._finder_info(app)[:8] != package.finder_identity
            or not software_stage._resource_fork_bytes(app)):
        raise software_stage.StageError(
            f"{package.title}: missing application Finder info or resource fork")

    for path, is_directory in entries:
        if path.parent == folder and path.name not in keep:
            if is_directory:
                shutil.rmtree(path)
            else:
                path.unlink()
    for path in folder.rglob(".DS_Store"):
        path.unlink()

    # Extraction and publication share the destination filesystem. Renaming
    # the original tree preserves both forks and Finder metadata on all entries.
    folder.rename(payload / package.folder)


def _publish(payload: Path, destination: Path) -> None:
    # A plain POSIX rename can replace a concurrent caller's empty directory.
    # Darwin's exclusive rename publishes the finished tree in one operation.
    rename_exclusive = ctypes.CDLL(None, use_errno=True).renamex_np
    rename_exclusive.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint)
    rename_exclusive.restype = ctypes.c_int
    if rename_exclusive(os.fsencode(payload), os.fsencode(destination), RENAME_EXCL):
        code = ctypes.get_errno()
        raise OSError(code, os.strerror(code), destination)


def prepare(destination: Path) -> Path:
    """Publish the two verified packages and their index at a new path."""
    if sys.platform != "darwin":
        raise software_stage.StageError("preparing Classic Software requires macOS")
    destination = Path(destination).expanduser().absolute()
    if os.path.lexists(destination):
        raise FileExistsError(f"destination already exists: {destination}")
    software_stage._require("unar")

    with tempfile.TemporaryDirectory(prefix=".sheep-classic-software-",
                                     dir=destination.parent) as temp:
        work = Path(temp)
        payload = work / "payload"
        payload.mkdir()
        rows = [INDEX_HEADER]
        for number, package in enumerate(PACKAGES):
            package_work = work / str(number)
            package_work.mkdir()
            _prepare_package(package, package_work, payload)
            rows.append("|".join(("1", "app", package.folder, package.title,
                                  package.credit, package.description)))
        (payload / INDEX_NAME).write_bytes(("\r".join(rows) + "\r").encode("mac_roman"))
        _publish(payload, destination)

    return destination


def cmd_prepare(args: argparse.Namespace) -> int:
    try:
        destination = prepare(args.destination)
    except (catalog.CatalogError, software_stage.StageError, OSError) as exc:
        print(f"classic-software prepare: {exc}", file=sys.stderr)
        return 1
    print(destination)
    return 0


def add_commands(parser: argparse.ArgumentParser) -> None:
    commands = parser.add_subparsers(dest="classic_software_cmd", required=True)
    command = commands.add_parser("prepare", help="download and prepare the Classic Software folder")
    command.add_argument("destination", type=Path, help="new folder inside an existing directory")
    command.set_defaults(func=cmd_prepare)


def main() -> int:
    parser = argparse.ArgumentParser(prog="classic-software")
    add_commands(parser)
    args = parser.parse_args()
    try:
        return args.func(args)
    except KeyboardInterrupt:
        print("\nclassic-software: interrupted", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
