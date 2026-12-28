"""Offline fork replacement, on the synthetic volume of the read-only HFS+ reader's tests."""
import hashlib
import shutil
import struct

import pytest

import ns_hfs_disk_receipt as receipt
import run_fractal_carbon_workload as fractal
import test_ns_hfs_disk_receipt as synthetic
from sse2e import hfs_replace

OLD_BLOCKS = {20, 22, 24, 26, 28}
USED = {*range(9), 20, 49}      # header, trees, the file's one block, alternate header


def _image(tmp_path, used=USED, data=None):
    data = data or synthetic.image()
    bitmap = (synthetic.BASE + 3) * synthetic.BS
    for block in used:
        data[bitmap + block // 8] |= 0x80 >> block % 8
    path = tmp_path / "clone.dsk"
    path.write_bytes(data)
    return path


def _fragmented_image(tmp_path):
    """The file with three data extents and two resource extents, all inside its catalog record."""
    data = synthetic.image()
    record = bytearray(synthetic.catalog_record(size=1500, total=3, resource_size=1000,
                                                resource_total=2))
    value = 2 + struct.unpack_from(">H", record)[0]
    struct.pack_into(">6I", record, value + 88 + 16, 20, 1, 22, 1, 24, 1)
    struct.pack_into(">4I", record, value + 168 + 16, 26, 1, 28, 1)
    leaf = (synthetic.BASE + 6) * synthetic.BS
    data[leaf:leaf + synthetic.BS] = synthetic.node(
        -1, [synthetic.catalog_folder_record(2, 1, "untitled"), record])
    for block in OLD_BLOCKS:
        at = (synthetic.BASE + block) * synthetic.BS
        data[at:at + synthetic.BS] = bytes([block]) * synthetic.BS
    return _image(tmp_path, (USED - {20}) | OLD_BLOCKS, data)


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


def _item(path):
    reader = receipt.Reader(path)
    try:
        vol = receipt.select_volume(reader, receipt.parse_apm(reader), "untitled")[1]
        return next(i for i in vol.catalog_inventory() if i["type"] == "file")
    finally:
        reader.close()


@pytest.mark.parametrize("data, rsrc", [(b"d" * 1300, b"r" * 900), (b"short", b"")])
def test_a_fragmented_file_leaves_no_old_extent_behind(one_volume, tmp_path, data, rsrc):
    path = _fragmented_image(tmp_path)
    forks, blocks, _, before = _read(path)
    assert blocks == OLD_BLOCKS and [len(f) for f in forks] == [1500, 1000]
    hfs_replace.replace_forks(path, "/VM Storage", data, rsrc)
    forks, blocks, used, counters = _read(path)
    assert forks == [data, rsrc]
    assert used == (USED - {20}) | blocks and not blocks & (USED - {20})
    assert counters["freeBlocks"] - before["freeBlocks"] == len(OLD_BLOCKS) - len(blocks)
    raw = _item(path)["recordSpan"].raw
    value = 2 + struct.unpack_from(">H", raw)[0]
    for at in (88, 168):        # seven of the eight extent slots in each fork are empty
        assert raw[value + at + 24:value + at + 80] == bytes(56)


def test_a_file_with_overflow_extents_is_refused(one_volume, tmp_path):
    path = _image(tmp_path, data=synthetic.image(size=1024, total=2, primary_count=1))
    before = path.read_bytes()
    with pytest.raises(ValueError, match="extents-overflow"):
        hfs_replace.replace_forks(path, "/VM Storage", b"d", b"")
    assert path.read_bytes() == before


@pytest.mark.parametrize("copies", [0, 2])
def test_exactly_one_file_must_match(one_volume, monkeypatch, tmp_path, copies):
    path = _image(tmp_path)
    before = path.read_bytes()
    item = _item(path)
    monkeypatch.setattr(receipt.Volume, "catalog_inventory", lambda self: [item] * copies)
    with pytest.raises(ValueError, match=f"expected one file '/VM Storage', found {copies}"):
        hfs_replace.replace_forks(path, "/VM Storage", b"d", b"")
    assert path.read_bytes() == before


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
    header[74] = 1      # zero in every MacBinary version
    with pytest.raises(ValueError, match="not a MacBinary file"):
        hfs_replace.macbinary_forks(bytes(header) + raw[128:])


@pytest.mark.parametrize("damage, error", [
    (None, None), ("data", "dataFork sha256"), ("rsrc", "resourceFork sha256")])
def test_carbonlib_install_checks_both_forks(one_volume, monkeypatch, tmp_path, damage, error):
    forks = {"data": b"d" * 1300, "rsrc": b"r" * 900}
    monkeypatch.setattr(fractal, "CARBONLIB_PATH", "/VM Storage")
    monkeypatch.setattr(fractal, "CARBONLIB16_SHA256", hashlib.sha256(forks["data"]).hexdigest())
    monkeypatch.setattr(fractal, "CARBONLIB16_RSRC_SHA256",
                        hashlib.sha256(forks["rsrc"]).hexdigest())
    if damage:
        forks[damage] = b"X" + forks[damage][1:]
    header = bytearray(128)
    header[1:3] = b"\x01x"
    struct.pack_into(">II", header, 83, len(forks["data"]), len(forks["rsrc"]))
    macbinary = tmp_path / "CarbonLib.bin"
    macbinary.write_bytes(bytes(header) + forks["data"].ljust(1408, b"\0") + forks["rsrc"])

    def install():
        return fractal.prepare_carbonlib16_disk(
            _fragmented_image(tmp_path), macbinary, tmp_path / "out.dsk",
            run_fn=lambda cmd, check: shutil.copyfile(cmd[2], cmd[3]))

    if error:
        with pytest.raises(RuntimeError, match=error):
            install()
    else:
        receipt_ = install()
        assert (receipt_["dataSize"], receipt_["rsrcSize"]) == (1300, 900)
