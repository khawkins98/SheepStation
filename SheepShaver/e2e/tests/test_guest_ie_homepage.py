"""#3608/#3634: IE home-page edit on a private clone."""
from __future__ import annotations

import struct
import sys
from pathlib import Path

import pytest

E2E = Path(__file__).resolve().parents[1]
if str(E2E) not in sys.path:
    sys.path.insert(0, str(E2E))

from sse2e import guest_ie_homepage as h  # noqa: E402


def _fork(url: bytes, name: bytes = b"WWWHomePage", rid: int = 11358) -> bytes:
    """A minimal resource fork holding one named 'ICRP' resource with the home-page payload."""
    data = h._record(url)
    doff = 256
    types = struct.pack(">H", 0) + b"ICRP" + struct.pack(">HH", 0, 10)
    refs = struct.pack(">hhI", rid, 0, 0) + b"\0\0\0\0"
    names = bytes([len(name)]) + name
    rmap = bytearray(28) + types + refs
    struct.pack_into(">HH", rmap, 24, 28, len(rmap))
    rmap += names
    moff = doff + len(data)
    head = struct.pack(">IIII", doff, moff, len(data), len(rmap))
    rmap[:16] = head
    return head + bytes(doff - 16) + data + bytes(rmap)


def _image(path: Path, data_fork: bytes, rsrc_fork: bytes) -> None:
    """Flat image: the data fork at 4096, the resource fork at 16384, identity-mapped."""
    body = bytearray(b"\xAA" * 32768)
    body[4096:4096 + len(data_fork)] = data_fork
    body[16384:16384 + len(rsrc_fork)] = rsrc_fork
    path.write_bytes(bytes(body))


@pytest.fixture
def flat(monkeypatch):
    def forks(image):
        raw = Path(image).read_bytes()
        out = []
        for kind, base in (("dataFork", 4096), ("resourceFork", 16384)):
            size = len(_fork(h.INSTALLED))
            out.append((kind, raw[base:base + size],
                        lambda a, b, base=base: [{"start": base + a, "end": base + b}]))
        return out
    monkeypatch.setattr(h, "_forks", forks)


def test_blank_rewrites_both_records_in_place(tmp_path, flat):
    source, clone = tmp_path / "source.dsk", tmp_path / "clone.dsk"
    _image(source, _fork(h.INSTALLED), _fork(h.INSTALLED))
    _image(clone, _fork(h.INSTALLED), _fork(h.INSTALLED))
    before = clone.read_bytes()
    edit = h.apply_blank(clone, source=source)
    after = clone.read_bytes()
    assert edit["after"] == "about:blank" and set(edit["offsets"]) == {"dataFork", "resourceFork"}
    changed = [i for i in range(len(after)) if after[i] != before[i]]
    old = len(h._record(h.INSTALLED))
    # Only bytes inside the two records changed: each fork's data area starts at +256.
    records = [range(base + 256, base + 256 + old) for base in (4096, 16384)]
    assert changed and all(any(i in r for r in records) for i in changed)
    assert after[4096 + 256:4096 + 256 + old] == h._record(h.BLANK).ljust(old, b"\0")
    assert h.summary_token(edit) == f"ie_home=blank-on-clone(sha={edit['after_sha256']})"
    assert source.read_bytes() == before


def test_second_apply_and_unknown_url_are_refused(tmp_path, flat):
    source, clone = tmp_path / "source.dsk", tmp_path / "clone.dsk"
    _image(source, _fork(h.INSTALLED), _fork(h.INSTALLED))
    _image(clone, _fork(h.INSTALLED), _fork(h.INSTALLED))
    h.apply_blank(clone, source=source)
    with pytest.raises(h.HomePageError, match="refusing to edit"):
        h.apply_blank(clone, source=source)
    other = tmp_path / "other.dsk"
    _image(other, _fork(b"http://example.com/"), _fork(b"http://example.com/"))
    with pytest.raises(h.HomePageError, match="refusing to edit"):
        h.apply_blank(other, source=source)


def test_wrong_resource_name_is_refused(tmp_path, flat):
    source, clone = tmp_path / "source.dsk", tmp_path / "clone.dsk"
    _image(source, _fork(h.INSTALLED, name=b"HomePageXXX"), _fork(h.INSTALLED))
    _image(clone, _fork(h.INSTALLED, name=b"HomePageXXX"), _fork(h.INSTALLED))
    with pytest.raises(h.HomePageError, match="refusing to edit"):
        h.apply_blank(clone, source=source)
    assert clone.read_bytes() == source.read_bytes()


def test_source_itself_is_refused(tmp_path):
    image = tmp_path / "system.dsk"
    image.write_bytes(b"")
    with pytest.raises(h.HomePageError, match="source image"):
        h.apply_blank(image, source=image)


def test_as_installed_token():
    assert h.summary_token(None) == "ie_home=as-installed"


def _pair(tmp_path):
    source, clone = tmp_path / "source.dsk", tmp_path / "clone.dsk"
    _image(source, _fork(h.INSTALLED), _fork(h.INSTALLED))
    _image(clone, _fork(h.INSTALLED), _fork(h.INSTALLED))
    return source, clone


def test_source_with_different_offsets_is_refused(tmp_path, monkeypatch, flat):
    source, clone = _pair(tmp_path)
    real = h._forks

    def shifted(image):
        out = real(image)
        if Path(image) == source:
            out = [(k, d, lambda a, b, m=m: [{"start": s["start"] + 2, "end": s["end"] + 2}
                                              for s in m(a, b)]) for k, d, m in out]
        return out
    monkeypatch.setattr(h, "_forks", shifted)
    before = clone.read_bytes()
    with pytest.raises(h.HomePageError, match="records differ"):
        h.apply_blank(clone, source=source)
    assert clone.read_bytes() == before


def test_record_split_across_extents_is_refused(tmp_path, monkeypatch, flat):
    source, clone = _pair(tmp_path)
    real = h._forks

    def split(image):
        def two(a, b, m):
            first = m(a, b)[0]
            return [{"start": first["start"], "end": first["start"] + 4},
                    {"start": first["start"] + 4, "end": first["end"]}]
        return [(k, d, lambda a, b, m=m: two(a, b, m)) for k, d, m in real(image)]
    monkeypatch.setattr(h, "_forks", split)
    with pytest.raises(h.HomePageError, match="spans 2 extents"):
        h.apply_blank(clone, source=source)


def test_bytes_at_the_mapped_offset_must_be_the_record(tmp_path, monkeypatch):
    # Both plans agree on an offset whose bytes are not the record (0xAA filler):
    # the pre-write read must refuse before any byte is written.
    source, clone = _pair(tmp_path)
    monkeypatch.setattr(h, "_plan", lambda image, url: [("dataFork", 0), ("resourceFork", 0)])
    before = clone.read_bytes()
    with pytest.raises(h.HomePageError, match="not the record"):
        h.apply_blank(clone, source=source)
    assert clone.read_bytes() == before


def test_readback_mismatch_is_refused(tmp_path, monkeypatch, flat):
    source, clone = _pair(tmp_path)
    real = h._plan
    monkeypatch.setattr(h, "_plan", lambda image, url: (
        [("dataFork", 1)] if url == h.BLANK else real(image, url)))
    with pytest.raises(h.HomePageError, match="did not read back"):
        h.apply_blank(clone, source=source)


def test_symlink_and_hardlink_to_source_are_refused(tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"x")
    (tmp_path / "link.dsk").symlink_to(source)
    (tmp_path / "hard.dsk").hardlink_to(source)
    for name in ("link.dsk", "hard.dsk"):
        with pytest.raises(h.HomePageError, match="source image"):
            h.apply_blank(tmp_path / name, source=source)


def test_unreadable_image_is_homepage_error_not_valueerror(tmp_path, monkeypatch):
    source, clone = tmp_path / "s.dsk", tmp_path / "c.dsk"
    source.write_bytes(b"\0" * 4096)
    clone.write_bytes(b"\0" * 4096)
    with pytest.raises(h.HomePageError):
        h.apply_blank(clone, source=source)

    def receipt_error(image):
        raise ValueError("catalog extent outside volume")  # ns_hfs_disk_receipt.ReceiptError is a ValueError
    monkeypatch.setattr(h, "_forks", receipt_error)
    with pytest.raises(h.HomePageError, match="unreadable home-page record"):
        h.apply_blank(clone, source=source)
