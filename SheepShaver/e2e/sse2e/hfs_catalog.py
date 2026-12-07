"""Raw HFS catalog-key search — does a volume carry a given ROOT-LEVEL file?

WHY NOT machfs (#1010, and this is the whole reason this module exists):
`machfs`'s catalog walk SILENTLY OMITS `Desktop DB` / `Desktop DF` even when the
records are present in the image. Verified on `e2e-apps.dsk`, whose raw bytes
contain both records while `Volume.read()` leaves them out of the root listing.
A machfs-based detector prints a clean, confident **zero** and reports a working
feature as broken. So this searches the bytes directly.

WHAT IT MATCHES: an HFS catalog key for a file whose parent is CNID 2 (the volume
root). The on-disk `CatKeyRec` is

    ckrKeyLen(1) ckrResrv1(1) ckrParID(4, big-endian) ckrCName(len byte + chars)

so a root-level entry named `Desktop DB` contains the byte run

    00 00 00 02  0A  "Desktop DB"
    \\__parent 2__/  \\_ name

which is what we look for. The leading key length and reserved byte are
deliberately NOT matched: they differ between leaf and index nodes, and the
B-tree legitimately repeats the same key in an index node — which is why a
present file can count 2, not 1 (measured: `e2e-apps.dsk` gives Desktop DB=2,
Desktop DF=1). Presence is `count >= 1`; the count itself is reported, never
asserted to be exactly one.

The pattern cannot be produced by the file name appearing as loose text: it is
anchored by the four-byte parent CNID and the Pascal length byte in front of it.

CANNOT-MEASURE vs ZERO: an unreadable or empty image raises `CatalogUnreadable`.
Nothing here ever returns 0 for a volume it could not read.
"""
from __future__ import annotations

import mmap
from dataclasses import dataclass
from pathlib import Path

# CNID 2 is the volume root directory in every HFS volume.
ROOT_CNID = 2

DESKTOP_DB = "Desktop DB"
DESKTOP_DF = "Desktop DF"


class CatalogUnreadable(Exception):
    """The image could not be read at all — NOT a measured absence."""


def root_catalog_key(name: str, parent_cnid: int = ROOT_CNID) -> bytes:
    """The byte run an HFS catalog key for `name` under `parent_cnid` must contain."""
    encoded = name.encode("mac_roman")
    if not 1 <= len(encoded) <= 31:
        raise ValueError(f"HFS file names are 1..31 bytes; {name!r} is {len(encoded)}")
    return parent_cnid.to_bytes(4, "big") + bytes([len(encoded)]) + encoded


def count_key_in_bytes(data: bytes, name: str, parent_cnid: int = ROOT_CNID) -> int:
    """Count occurrences of the catalog key for `name` in an in-memory image."""
    pattern = root_catalog_key(name, parent_cnid)
    count = 0
    index = data.find(pattern)
    while index != -1:
        count += 1
        index = data.find(pattern, index + 1)
    return count


def count_key_in_image(image: Path, name: str, parent_cnid: int = ROOT_CNID) -> int:
    """Count occurrences of the catalog key for `name` in a disk image on disk.

    Raises CatalogUnreadable rather than returning 0 when there is nothing to search.
    """
    image = Path(image)
    try:
        size = image.stat().st_size
    except OSError as exc:
        raise CatalogUnreadable(f"cannot stat {image}: {exc}") from exc
    if size == 0:
        raise CatalogUnreadable(f"{image} is empty — nothing to search")

    pattern = root_catalog_key(name, parent_cnid)
    count = 0
    try:
        with image.open("rb") as handle:
            with mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as mapped:
                index = mapped.find(pattern)
                while index != -1:
                    count += 1
                    index = mapped.find(pattern, index + 1)
    except OSError as exc:
        raise CatalogUnreadable(f"cannot read {image}: {exc}") from exc
    return count


@dataclass(frozen=True)
class DesktopDatabase:
    """Counts for the two Desktop Manager files at a volume root."""

    image: str
    desktop_db: int
    desktop_df: int

    @property
    def present(self) -> bool:
        """Both Desktop Manager files carry a root catalog record."""
        return self.desktop_db >= 1 and self.desktop_df >= 1

    def describe(self) -> str:
        return (f"{Path(self.image).name}: Desktop DB={self.desktop_db} "
                f"Desktop DF={self.desktop_df}")


def desktop_database(image: Path) -> DesktopDatabase:
    """Measure whether the guest's Desktop Manager built its database on `image`."""
    return DesktopDatabase(
        image=str(image),
        desktop_db=count_key_in_image(image, DESKTOP_DB),
        desktop_df=count_key_in_image(image, DESKTOP_DF),
    )
