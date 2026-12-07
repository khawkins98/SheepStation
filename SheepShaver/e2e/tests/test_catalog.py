import json
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

from sheeplib import catalog  # noqa: E402


def test_seed_manifest_loads_and_is_wellformed():
    entries = catalog.load()
    assert entries, "the shipped seed manifest must not be empty"
    ids = [e.id for e in entries]
    assert len(ids) == len(set(ids)), "entry ids must be unique"
    for entry in entries:
        assert entry.title and entry.url and entry.source
        assert entry.source in ("internet-archive", "macintosh-garden")
        if entry.source == "internet-archive":
            assert entry.ia_identifier and entry.ia_file, entry.id
            assert entry.sha256, f"{entry.id}: an auto-fetched entry must pin a checksum"


def test_macintosh_garden_entries_never_auto_fetch(tmp_path, monkeypatch):
    def explode(*args, **kwargs):
        raise AssertionError("a link-out source must never be downloaded")
    monkeypatch.setattr(catalog, "_download", explode)

    entry = catalog.Entry(id="x", title="X", source="macintosh-garden",
                          url="https://macintoshgarden.org/apps/x", notes="")
    result = catalog.resolve(entry, cache_dir=tmp_path)

    assert isinstance(result, catalog.LinkOut)
    assert result.url == "https://macintoshgarden.org/apps/x"
    assert result.reason


def test_internet_archive_entry_fetches_and_verifies_checksum(tmp_path, monkeypatch):
    payload = b"pretend archive bytes"
    import hashlib
    digest = hashlib.sha256(payload).hexdigest()

    def fake_download(url, destination, *, progress=None):
        Path(destination).write_bytes(payload)
    monkeypatch.setattr(catalog, "_download", fake_download)

    entry = catalog.Entry(id="y", title="Y", source="internet-archive",
                          url="https://archive.org/details/y", notes="",
                          ia_identifier="y", ia_file="y.sit", sha256=digest)
    result = catalog.resolve(entry, cache_dir=tmp_path)

    assert isinstance(result, catalog.Fetched)
    assert result.path.read_bytes() == payload


def test_a_checksum_mismatch_is_refused(tmp_path, monkeypatch):
    def fake_download(url, destination):
        Path(destination).write_bytes(b"tampered")
    monkeypatch.setattr(catalog, "_download", fake_download)

    entry = catalog.Entry(id="z", title="Z", source="internet-archive",
                          url="https://archive.org/details/z", notes="",
                          ia_identifier="z", ia_file="z.sit", sha256="0" * 64)
    with pytest.raises(catalog.CatalogError, match="checksum"):
        catalog.resolve(entry, cache_dir=tmp_path)


def test_a_failed_download_leaves_no_partial_file(tmp_path, monkeypatch):
    def fake_download(url, destination):
        Path(destination).write_bytes(b"half")
        raise OSError("connection reset")
    monkeypatch.setattr(catalog, "_download", fake_download)

    entry = catalog.Entry(id="p", title="P", source="internet-archive",
                          url="https://archive.org/details/p", notes="",
                          ia_identifier="p", ia_file="p.sit", sha256="0" * 64)
    with pytest.raises(catalog.CatalogError):
        catalog.resolve(entry, cache_dir=tmp_path)
    # Assert the directory is genuinely empty -- not just "no *.sit files".
    # The partial is named f".{ia_file}.partial" (e.g. ".p.sit.partial"),
    # which a "*.sit" glob never matches regardless of whether cleanup ran;
    # list(tmp_path.iterdir()) catches dotfiles and any other stray name.
    leftover = list(tmp_path.iterdir())
    assert not leftover, f"a failed fetch must not leave anything behind, found {leftover}"


@pytest.mark.parametrize("ia_file", ["/etc/passwd", "../escape.sit", "sub/dir.sit", ".hidden.sit"])
def test_an_unsafe_ia_file_is_rejected(tmp_path, ia_file):
    # cache_dir / entry.ia_file is a plain Path join: an absolute ia_file
    # DISCARDS cache_dir entirely, and "../" or a nested separator walks out
    # of it. Unreachable with the bundled manifest (hand-authored plain
    # names), but load() accepts any manifest path, so this is one flag away
    # from live -- reject anything that isn't a bare filename before it ever
    # reaches a Path join.
    entry = catalog.Entry(id="unsafe", title="Unsafe", source="internet-archive",
                          url="https://archive.org/details/unsafe", notes="",
                          ia_identifier="unsafe", ia_file=ia_file, sha256="0" * 64)
    with pytest.raises(catalog.CatalogError, match="plain filename"):
        catalog.resolve(entry, cache_dir=tmp_path)


def test_download_stops_at_the_size_cap(tmp_path, monkeypatch):
    # A wrong or hostile ia_file must not be able to fill the disk before the
    # sha256 check ever runs. Shrink the cap so the test doesn't need to
    # actually move gigabytes.
    monkeypatch.setattr(catalog, "_MAX_DOWNLOAD_BYTES", 1024)

    class FakeResponse:
        def __enter__(self):
            return self

        def __exit__(self, *exc):
            return False

        def read(self, n):
            # Keep handing back data forever; the cap must be what stops this,
            # not the fake server running out.
            return b"x" * n

    monkeypatch.setattr(catalog.urllib.request, "urlopen", lambda *a, **k: FakeResponse())

    entry = catalog.Entry(id="huge", title="Huge", source="internet-archive",
                          url="https://archive.org/details/huge", notes="",
                          ia_identifier="huge", ia_file="huge.sit", sha256="0" * 64)
    with pytest.raises(catalog.CatalogError):
        catalog.resolve(entry, cache_dir=tmp_path)

    leftover = list(tmp_path.iterdir())
    assert not leftover, f"a capped download must not leave anything behind, found {leftover}"
