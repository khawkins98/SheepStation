"""A seeded catalogue of software to load into a running guest.

Fetch mode is per-source, deliberately: Internet Archive has permanent
identifiers, a real metadata API, and terms that expect automated access, so
its entries auto-download and are checksum-verified before use. Macintosh
Garden has no public API -- infinite-mac's large catalogue exists because
that site's maintainer *gave* them a data dump when asked, not because
anyone scraped it. Deep-linking Garden downloads is exactly the behaviour
that generosity was an alternative to, so Garden entries link out to their
page for a human to download and drag in instead.

resolve() therefore must never call _download() for a link-out source; one
of the tests in test_catalog.py enforces this directly.
"""

from __future__ import annotations

import hashlib
import json
import os
import tempfile
import urllib.request
from dataclasses import dataclass
from pathlib import Path

_SEED_MANIFEST = Path(__file__).with_name("catalog-seed.json")
_DOWNLOAD_TIMEOUT_SECONDS = 30
# A sane ceiling so a wrong or hostile ia_file can't fill the disk before the
# sha256 check ever runs -- generous for any real catalogue asset (classic
# Mac software, not modern media), but bounded.
_MAX_DOWNLOAD_BYTES = 2 * 1024 * 1024 * 1024

# Kept in one place so resolve() and the manifest schema agree with each
# other and with the loader's validation.
AUTO_FETCH_SOURCES = frozenset({"internet-archive"})
LINK_OUT_SOURCES = frozenset({"macintosh-garden"})

_LINK_OUT_REASONS = {
    "macintosh-garden": (
        "Macintosh Garden has no public download API; deep-linking its "
        "files would be the behaviour its maintainer's data-sharing with "
        "other catalogues was an alternative to. Open the page and drag "
        "the downloaded file in."
    ),
}


class CatalogError(Exception):
    """The manifest is malformed, or an entry could not be fetched safely."""


@dataclass(frozen=True)
class Entry:
    id: str
    title: str
    source: str
    url: str
    notes: str
    ia_identifier: str | None = None
    ia_file: str | None = None
    sha256: str | None = None


@dataclass(frozen=True)
class Fetched:
    path: Path
    # Whether this resolve found a checksum-verified copy already in cache_dir
    # (no network) versus just downloaded it. The download cache and the
    # image-build cache in software_stage.stage() are separate layers --
    # this bit is about the former, and callers report it separately.
    cached: bool


@dataclass(frozen=True)
class LinkOut:
    url: str
    reason: str


def load(path: Path | None = None) -> list[Entry]:
    """Load catalogue entries from the seed manifest (or `path`)."""
    manifest_path = Path(path) if path is not None else _SEED_MANIFEST
    try:
        raw = json.loads(manifest_path.read_text())
    except OSError as exc:
        raise CatalogError(f"cannot read catalogue manifest {manifest_path}: {exc}") from exc
    except json.JSONDecodeError as exc:
        raise CatalogError(f"malformed catalogue manifest {manifest_path}: {exc}") from exc

    entries_raw = raw.get("entries") if isinstance(raw, dict) else raw
    if not isinstance(entries_raw, list):
        raise CatalogError(f"{manifest_path}: expected a top-level 'entries' list")

    entries = []
    for item in entries_raw:
        try:
            entries.append(Entry(
                id=item["id"],
                title=item["title"],
                source=item["source"],
                url=item["url"],
                notes=item.get("notes", ""),
                ia_identifier=item.get("ia_identifier"),
                ia_file=item.get("ia_file"),
                sha256=item.get("sha256"),
            ))
        except KeyError as exc:
            raise CatalogError(f"{manifest_path}: entry missing required field {exc}") from exc
    return entries


def _download(url: str, destination: Path, *, progress=None) -> None:
    """The single network seam. Tests monkeypatch this out.

    A timeout applies to every blocking socket operation (connect, and each
    read) so a stalled or silent server cannot hang the caller forever --
    resolve()'s except-and-wrap turns the resulting socket.timeout /
    URLError into a CatalogError naming the entry, same as any other
    download failure.
    """
    request = urllib.request.Request(url, headers={"User-Agent": "sheeplib-catalog/1"})
    written = 0
    with urllib.request.urlopen(request, timeout=_DOWNLOAD_TIMEOUT_SECONDS) as response, \
            open(destination, "wb") as fp:
        raw_total = response.headers.get("Content-Length")
        try:
            total = int(raw_total) if raw_total is not None else None
            if total is not None and total < 0:
                total = None
        except (TypeError, ValueError):
            total = None
        if progress:
            progress("fetch", completed=0, total=total)
        while True:
            chunk = response.read(1024 * 1024)
            if not chunk:
                break
            written += len(chunk)
            if written > _MAX_DOWNLOAD_BYTES:
                raise OSError(
                    f"download exceeded the {_MAX_DOWNLOAD_BYTES}-byte safety cap")
            fp.write(chunk)
            # Content-Length is producer metadata, not a measurement. If the body
            # disproves it, explicitly fall back to indeterminate progress so a
            # consumer cannot retain a stale 100% (or reject an over-100%) event.
            if total is not None and written > total:
                total = None
            if progress:
                progress("fetch", completed=written, total=total)


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as fp:
        while True:
            chunk = fp.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def resolve(entry: Entry, *, cache_dir: Path, progress=None) -> Fetched | LinkOut:
    """Resolve `entry` to either a locally-fetched file (Fetched) or a page
    the human must visit themselves (LinkOut). Never downloads for a
    link-out source."""
    if entry.source in LINK_OUT_SOURCES:
        reason = _LINK_OUT_REASONS.get(
            entry.source, f"{entry.source} entries are not auto-fetched.")
        return LinkOut(url=entry.url, reason=reason)

    if entry.source not in AUTO_FETCH_SOURCES:
        raise CatalogError(f"{entry.id}: unknown catalogue source {entry.source!r}")

    if not entry.ia_identifier:
        raise CatalogError(f"{entry.id}: internet-archive entry is missing ia_identifier")
    if not entry.ia_file:
        raise CatalogError(f"{entry.id}: internet-archive entry is missing ia_file")
    if not entry.sha256:
        raise CatalogError(f"{entry.id}: internet-archive entry is missing sha256")
    # `cache_dir / entry.ia_file` is a plain Path join: if ia_file were an
    # absolute path (e.g. "/etc/x") the join would DISCARD cache_dir
    # entirely, and "../x" walks out of it -- either escapes the cache
    # directory. Unreachable with the bundled manifest (its ia_file values
    # are hand-authored plain names), but load() accepts any manifest path,
    # so this is one flag away from live; reject anything that isn't a bare
    # filename up front.
    if os.sep in entry.ia_file or (os.altsep and os.altsep in entry.ia_file) \
            or entry.ia_file.startswith("."):
        raise CatalogError(
            f"{entry.id}: ia_file must be a plain filename, got {entry.ia_file!r}")

    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    destination = cache_dir / entry.ia_file
    if destination.is_file() and _sha256_file(destination) == entry.sha256:
        if progress:
            progress("cache-hit")
        return Fetched(path=destination, cached=True)

    # entry.url is the human-facing details page, never a downloadable file --
    # the real file always lives at this identifier/file path on archive.org,
    # so there is no fallback to entry.url here.
    download_url = f"https://archive.org/download/{entry.ia_identifier}/{entry.ia_file}"

    # Same fix as software_stage.stage()'s image-build partial: a
    # deterministic partial name (".{ia_file}.partial") is shared by any two
    # concurrent resolve() calls for the SAME entry, so they can truncate/
    # delete each other's in-flight download despite os.replace() being
    # atomic -- the name, not the rename, is what needs to be unique.
    fd, partial_name = tempfile.mkstemp(prefix=f".{entry.ia_file}.", suffix=".partial",
                                        dir=cache_dir)
    os.close(fd)
    partial = Path(partial_name)
    try:
        try:
            _download(download_url, partial, progress=progress)
        except Exception as exc:
            raise CatalogError(f"{entry.id}: download failed: {exc}") from exc

        if progress:
            progress("verify")
        measured = _sha256_file(partial)
        if measured != entry.sha256:
            raise CatalogError(
                f"{entry.id}: checksum mismatch (expected {entry.sha256}, got {measured})")

        os.replace(partial, destination)
    finally:
        # Cancellation can arrive after download, while reporting or hashing the
        # partial. Cover the whole pre-commit interval so only this invocation's
        # unique temporary is removed and completed cache entries remain intact.
        if partial.exists():
            partial.unlink()
    return Fetched(path=destination, cached=False)
