"""Offline fork replacement, on the synthetic volume of the read-only HFS+ reader's tests."""
import struct

import pytest

import ns_hfs_disk_receipt as receipt
import test_ns_hfs_disk_receipt as synthetic
from sse2e import hfs_replace

USED = {*range(9), 20, 49}      # header, trees, the file's one block, alternate header


def _image(tmp_path, used=USED):
    data = synthetic.image()
    bitmap = (synthetic.BASE + 3) * synthetic.BS
    for block in used:
        data[bitmap + block // 8] |= 0x80 >> block % 8
    path = tmp_path / "clone.dsk"
    path.write_bytes(data)
    return path


def _read(path):
    reader = receipt.Reader(path)
    try:
        vol = receipt.select_volume(reader, receipt.parse_apm(reader), "untitled")[1]
        item = next(i for i in vol.catalog_inventory() if i["type"] == "file")
        forks = []
        for name in ("dataFork", "resourceFork"):
            fact = item[name]
            forks.append(vol.read_fork(receipt.Fork(
                fact["size"], fact["totalBlocks"],
                [receipt.Extent(*e) for e in fact["extents"]]), name) if fact["size"] else b"")
        bits = "".join(f"{b:08b}" for b in vol.read_fork(vol.allocation, "bitmap"))
        blocks = {b for f in ("dataFork", "resourceFork") for s, n in item[f]["extents"]
                  for b in range(s, s + n)}
        return forks, blocks, {i for i, bit in enumerate(bits) if bit == "1"}, vol.counters
    finally:
        reader.close()


@pytest.fixture
def one_volume(monkeypatch):
    # The synthetic disk has a second, empty partition of the same type.
    select = receipt.select_volume
    monkeypatch.setattr(hfs_replace.hfsplus, "select_volume",
                        lambda reader, parts, selector="untitled": select(reader, parts, selector))


@pytest.mark.parametrize("data, rsrc", [(b"d" * 1300, b"r" * 512), (b"short", b"")])
def test_both_forks_read_back_and_the_bitmap_matches(one_volume, tmp_path, data, rsrc):
    path = _image(tmp_path)
    before = _read(path)[3]
    hfs_replace.replace_forks(path, "/VM Storage", data, rsrc)
    forks, blocks, used, counters = _read(path)
    assert forks == [data, rsrc]
    assert used == (USED - {20}) | blocks and not blocks & (USED - {20})
    assert counters["freeBlocks"] - before["freeBlocks"] == 1 - len(blocks)


def test_a_full_volume_is_left_alone(one_volume, tmp_path):
    path = _image(tmp_path, used=range(50))
    before = path.read_bytes()
    with pytest.raises(ValueError, match="no run of 2 free blocks"):
        hfs_replace.replace_forks(path, "/VM Storage", b"d" * 1000, b"")
    assert path.read_bytes() == before


def test_macbinary_forks():
    header = bytearray(128)
    header[1:3] = b"\x01x"
    struct.pack_into(">II", header, 83, 3, 2)
    raw = bytes(header) + b"abc".ljust(128, b"\0") + b"rs"
    assert hfs_replace.macbinary_forks(raw + bytes(126)) == (b"abc", b"rs")
    with pytest.raises(ValueError):
        hfs_replace.macbinary_forks(raw[:-1])
    with pytest.raises(ValueError):
        hfs_replace.macbinary_forks(b"not MacBinary")
