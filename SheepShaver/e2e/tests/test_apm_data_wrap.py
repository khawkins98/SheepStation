import importlib.util
import struct
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).parents[2] / "tools"
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(TOOLS / "sheeplib"))

import apm  # noqa: E402
import media  # noqa: E402

BS = 512


def _bare_hfs(blocks: int = 8, name: str = "Software") -> bytes:
    body = bytearray(blocks * BS)
    struct.pack_into(">H", body, 2 * BS, apm.BD)
    encoded = name.encode("latin1")
    body[2 * BS + 0x24] = len(encoded)
    body[2 * BS + 0x25:2 * BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def test_wrap_produces_an_inspectable_data_volume(tmp_path):
    image = apm.wrap_hfs_data_only(_bare_hfs(), name="Software")
    path = tmp_path / "wrapped.img"
    path.write_bytes(image)

    info = media.inspect(path)

    assert info.kind == "apm-hfs-data"
    assert info.volume == "Software"
    assert info.is_bootable is False


def test_wrap_writes_no_driver_partition(tmp_path):
    image = apm.wrap_hfs_data_only(_bare_hfs())
    _, parts = apm.parse(image)

    assert [p.type for p in parts] == ["Apple_HFS"]


def test_wrap_preserves_the_volume_bytes_exactly(tmp_path):
    hfs = _bare_hfs(blocks=12, name="Payload")
    image = apm.wrap_hfs_data_only(hfs, name="Payload")
    _, parts = apm.parse(image)
    part = parts[0]

    start = part.start * BS
    assert image[start:start + len(hfs)] == hfs


def test_wrap_rejects_a_volume_that_is_not_a_whole_number_of_blocks():
    hfs = _bare_hfs()[:-1]

    with pytest.raises(ValueError):
        apm.wrap_hfs_data_only(hfs)


def test_wrap_rejects_a_volume_too_small_for_boot_blocks_and_mdb():
    hfs = bytes(2 * BS)  # too small to hold boot blocks (0-1) plus an MDB (block 2)

    with pytest.raises(ValueError):
        apm.wrap_hfs_data_only(hfs)


# --- Task 10: ATAPI sector alignment ---------------------------------------------------
#
# `sheep preflight --optical` -- the same gate `insert_runtime_optical_impl` runs before
# it will touch a running emulator -- refuses any image whose byte length is not a whole
# multiple of 2,048: the native ATAPI backend consumes 2,048-byte sectors directly. Found
# by actually running `sheep stage` on a real catalogue archive and feeding the result to
# `sheep preflight --optical`, which rejected every apm-hfs-data image ever produced
# ("optical image must be a non-empty multiple of 2,048 bytes") -- wrap_hfs_data_only only
# ever rounded to 512-byte (BS) blocks, never to the 2,048-byte transport unit.

OPTICAL_SECTOR_BYTES = 2048


def test_wrap_pads_to_a_2048_byte_optical_sector_boundary():
    # 9 HFS blocks: DATA_HFS_START(64) + 9 = 73 blocks = 37,376 bytes, NOT a multiple of
    # 2048 (37,376 % 2048 == 1,536) -- deliberately not a multiple of 4 blocks, so this
    # only passes if the wrapper actually pads rather than by chance alignment.
    image = apm.wrap_hfs_data_only(_bare_hfs(blocks=9), name="Software")

    assert len(image) % OPTICAL_SECTOR_BYTES == 0


def test_wrap_pad_is_untracked_trailing_space_outside_the_declared_partition():
    hfs = _bare_hfs(blocks=9, name="Software")
    image = apm.wrap_hfs_data_only(hfs, name="Software")
    _, parts = apm.parse(image)

    # The map declares exactly one partition (Apple_HFS); the padding is not a second
    # Apple_Free entry, just raw trailing bytes the map count says nothing about.
    assert [p.type for p in parts] == ["Apple_HFS"]
    part = parts[0]
    # The declared Apple_HFS partition's own start/count are unaffected -- it still
    # describes exactly the HFS bytes handed in, nothing more.
    assert part.count * BS == len(hfs)
    partition_end = (part.start + part.count) * BS
    assert partition_end < len(image), "padding must exist beyond the declared partition"
    # Everything past the partition is untouched trailing zero bytes, not stray data.
    assert image[partition_end:] == bytes(len(image) - partition_end)


def test_wrap_still_classifies_as_apm_hfs_data_with_intact_bounds_after_padding(tmp_path):
    hfs = _bare_hfs(blocks=9, name="Software")
    image = apm.wrap_hfs_data_only(hfs, name="Software")
    path = tmp_path / "padded.img"
    path.write_bytes(image)

    info = media.inspect(path)

    assert info.kind == "apm-hfs-data"
    assert info.volume == "Software"
    assert info.hfs_blocks * BS == len(hfs)
    assert (info.hfs_start + info.hfs_blocks) * BS <= len(image)


def test_wrap_hfs_with_driver_is_unaffected_by_optical_padding():
    """The bootable sibling never goes through the ATAPI transport, so it must keep
    producing exactly the same (not necessarily 2048-aligned) layout this change did not
    touch -- confirms only wrap_hfs_data_only pads."""
    hfs = bytearray(_bare_hfs(blocks=9, name="Bootable"))
    struct.pack_into(">H", hfs, 0, apm.LK)
    driver = b"\x60\x00" * 37  # arbitrary non-empty payload; only length is exercised here

    image = apm.wrap_hfs_with_driver(bytes(hfs), driver, name="Bootable")

    free_blocks = 16
    # Layout formula from wrap_hfs_with_driver itself: prefix (SYNTH_HFS_START blocks) +
    # the HFS image rounded up to a whole block + a fixed 16-block free tail. This total
    # is NOT generally a multiple of 2048 -- exactly the point: only the data-only wrapper
    # (used for the ATAPI/optical-insert path) needs that alignment.
    hfs_blocks = (len(hfs) + BS - 1) // BS
    expected_length = apm.SYNTH_HFS_START * BS + hfs_blocks * BS + free_blocks * BS
    assert len(image) == expected_length
