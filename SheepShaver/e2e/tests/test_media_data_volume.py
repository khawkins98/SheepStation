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


def _hfs_partition(blocks: int, name: str = "Software", boot_block: bool = True) -> bytes:
    """A minimal HFS partition body: block 0 boot blocks, block 2 MDB."""
    body = bytearray(blocks * BS)
    if boot_block:
        struct.pack_into(">H", body, 0, apm.LK)
    struct.pack_into(">H", body, 2 * BS, apm.BD)          # MDB signature
    encoded = name.encode("latin1")
    body[2 * BS + 0x24] = len(encoded)
    body[2 * BS + 0x25:2 * BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def _apm_image(part: bytes, ptype: str = "Apple_HFS") -> bytes:
    """Block 0 DDM, block 1 partition entry, then the partition body at block 64."""
    start = 64
    total = start * BS + len(part)
    buf = bytearray(total)
    struct.pack_into(">H", buf, 0, apm.DDM_SIG)
    struct.pack_into(">H", buf, BS, apm.PM_SIG)
    struct.pack_into(">I", buf, BS + apm.PM_MAP_CNT, 1)
    struct.pack_into(">I", buf, BS + apm.PM_PY_START, start)
    struct.pack_into(">I", buf, BS + apm.PM_BLK_CNT, len(part) // BS)
    buf[BS + apm.PM_TYPE:BS + apm.PM_TYPE + len(ptype)] = ptype.encode("ascii")
    buf[start * BS:start * BS + len(part)] = part
    return bytes(buf)


def _hfsplus_product(*, journaled=False, hfsx=False, second_hfs=False,
                     bad_self=False, bad_ddm=False, overlap=False, out_of_bounds=False) -> bytes:
    """Minimal two-entry product map; the negative knobs each violate one contract."""
    map_count = 3 if second_hfs or overlap else 2
    total_blocks = 96
    buf = bytearray(total_blocks * BS)
    struct.pack_into(">H", buf, 0, apm.DDM_SIG)
    struct.pack_into(">H", buf, apm.DDM_BLK_SIZE, BS)
    struct.pack_into(">I", buf, apm.DDM_BLK_COUNT, total_blocks - (1 if bad_ddm else 0))

    def entry(idx, start, count, ptype):
        off = idx * BS
        struct.pack_into(">H", buf, off, apm.PM_SIG)
        struct.pack_into(">III", buf, off + apm.PM_MAP_CNT, map_count, start, count)
        encoded = ptype.encode()
        buf[off + apm.PM_TYPE:off + apm.PM_TYPE + len(encoded)] = encoded
        if ptype == "Apple_HFS":
            struct.pack_into(">I", buf, off + apm.PM_STATUS, apm.STATUS_WRITABLE)

    entry(1, 2 if bad_self else 1, map_count, "Apple_partition_map")
    hfs_start = 32
    entry(2, hfs_start, total_blocks if out_of_bounds else 32, "Apple_HFS")
    if second_hfs:
        entry(3, hfs_start + 40, 16, "Apple_HFS")
    elif overlap:
        entry(3, hfs_start + 8, 16, "Apple_Free")
    header = (hfs_start + 2) * BS
    buf[header:header + 2] = b"HX" if hfsx else b"H+"
    struct.pack_into(">I", buf, header + 4, 0x00002000 if journaled else 0)
    return bytes(buf)


def test_apm_hfs_without_boot_block_classifies_as_data_volume(tmp_path):
    image = tmp_path / "software.img"
    image.write_bytes(_apm_image(_hfs_partition(8, "Software", boot_block=False)))

    info = media.inspect(image)

    assert info.kind == "apm-hfs-data"
    assert info.is_data_volume is True
    assert info.is_bootable is False
    assert info.is_cd is False
    assert info.volume == "Software"


def test_apm_hfs_with_boot_block_still_classifies_as_bootable(tmp_path):
    image = tmp_path / "boot.img"
    image.write_bytes(_apm_image(_hfs_partition(8, "Bootable", boot_block=True)))

    info = media.inspect(image)

    assert info.kind == "apm-hfs"
    assert info.is_data_volume is False
    assert info.is_bootable is True


def test_bootable_legacy_media_accepts_zero_length_apple_extra_placeholder(tmp_path):
    image = tmp_path / "legacy-toast.img"
    contents = bytearray(_apm_image(_hfs_partition(8, "Bootable", boot_block=True)))
    struct.pack_into(">I", contents, BS + apm.PM_MAP_CNT, 2)
    extra = 2 * BS
    struct.pack_into(">H", contents, extra, apm.PM_SIG)
    struct.pack_into(">I", contents, extra + apm.PM_MAP_CNT, 2)
    struct.pack_into(">I", contents, extra + apm.PM_PY_START, 88)
    encoded = b"Apple_Extra"
    contents[extra + apm.PM_TYPE:extra + apm.PM_TYPE + len(encoded)] = encoded
    image.write_bytes(contents)

    assert media.inspect(image).kind == "apm-hfs"


def test_data_volume_is_rejected_as_a_boot_disk(tmp_path):
    image = tmp_path / "software.img"
    image.write_bytes(_apm_image(_hfs_partition(8, "Software", boot_block=False)))

    info = media.inspect(image)
    assert info.is_bootable is False


def test_complete_nonjournaled_hfsplus_product_is_accepted(tmp_path):
    image = tmp_path / "product.img"
    image.write_bytes(_hfsplus_product())
    assert media.inspect(image).kind == "apm-hfsplus-data"


@pytest.mark.parametrize("knob, message", [
    ("journaled", "journaled HFS\\+"),
    ("hfsx", "HFSX"),
    ("bad_self", "self-entry"),
    ("bad_ddm", "DDM"),
    ("second_hfs", "exactly one Apple_HFS"),
    ("out_of_bounds", "outside the media"),
])
def test_malformed_hfsplus_is_never_writable_product(tmp_path, knob, message):
    image = tmp_path / f"{knob}.img"
    image.write_bytes(_hfsplus_product(**{knob: True}))
    with pytest.raises(media.MediaError, match=message):
        media.inspect(image)


def test_overlapping_hfsplus_map_is_never_writable_product(tmp_path):
    image = tmp_path / "overlap.img"
    image.write_bytes(_hfsplus_product(overlap=True))
    with pytest.raises(media.MediaError, match="overlap"):
        media.inspect(image)


def test_hfsplus_product_rejects_zero_length_apple_extra_placeholder(tmp_path):
    image = tmp_path / "hfsplus-empty-extra.img"
    contents = bytearray(_hfsplus_product())
    for idx in (1, 2):
        struct.pack_into(">I", contents, idx * BS + apm.PM_MAP_CNT, 3)
    extra = 3 * BS
    struct.pack_into(">H", contents, extra, apm.PM_SIG)
    struct.pack_into(">I", contents, extra + apm.PM_MAP_CNT, 3)
    encoded = b"Apple_Extra"
    contents[extra + apm.PM_TYPE:extra + apm.PM_TYPE + len(encoded)] = encoded
    image.write_bytes(contents)

    with pytest.raises(media.MediaError, match="empty entry"):
        media.inspect(image)


def _retail_disc_map() -> bytes:
    """A retail Apple disc's map shape: Apple_Void padding and an Apple_Free tail past EOF.

    Both are ordinary on authentic 9.0.4 and 9.2.1 media. The image ends at the last
    block the HFS partition owns, so the trailing Apple_Free runs past EOF, and the map
    is padded with zero-length Apple_Void placeholders. Neither owns bytes any reader
    opens. Regression pin for the #1062/#1072 rejection of genuine boot media.
    """
    part = _hfs_partition(32, "Mac OS 9", boot_block=True)
    hfs_start, map_count = 64, 4
    total_blocks = hfs_start + len(part) // BS
    buf = bytearray(total_blocks * BS)
    struct.pack_into(">H", buf, 0, apm.DDM_SIG)

    def entry(idx, start, count, ptype):
        off = idx * BS
        struct.pack_into(">H", buf, off, apm.PM_SIG)
        struct.pack_into(">III", buf, off + apm.PM_MAP_CNT, map_count, start, count)
        buf[off + apm.PM_TYPE:off + apm.PM_TYPE + len(ptype)] = ptype.encode("ascii")

    entry(1, 1, map_count, "Apple_partition_map")
    entry(2, 0, 0, "Apple_Void")                       # zero-length placeholder
    entry(3, hfs_start, len(part) // BS, "Apple_HFS")
    entry(4, total_blocks, 8, "Apple_Free")            # tail 8 blocks past EOF
    buf[hfs_start * BS:hfs_start * BS + len(part)] = part
    return bytes(buf)


def test_retail_disc_map_with_void_padding_and_free_tail_is_accepted(tmp_path):
    image = tmp_path / "retail.iso"
    image.write_bytes(_retail_disc_map())

    info = media.inspect(image)
    assert info.kind == "apm-hfs"
    assert info.is_bootable is True
    assert info.volume == "Mac OS 9"


def test_out_of_bounds_real_partition_is_still_rejected(tmp_path):
    """Leniency covers inert types only: a real partition past EOF stays an error."""
    contents = bytearray(_retail_disc_map())
    struct.pack_into(">I", contents, 4 * BS + apm.PM_BLK_CNT, 8)
    encoded = b"Apple_HFS\0\0\0"
    contents[4 * BS + apm.PM_TYPE:4 * BS + apm.PM_TYPE + len(encoded)] = encoded
    image = tmp_path / "overrun.iso"
    image.write_bytes(bytes(contents))

    with pytest.raises(media.MediaError, match="outside the media"):
        media.inspect(image)
