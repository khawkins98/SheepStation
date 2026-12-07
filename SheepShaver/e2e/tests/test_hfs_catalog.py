"""Offline coverage for the raw HFS catalog-key detector (#1010).

This detector exists because `machfs` silently omits `Desktop DB`/`Desktop DF`
from its catalog walk, so the instrument itself needs controls: a positive one
that proves it fires, and negatives that prove it is not just matching text.
"""
from __future__ import annotations

import pytest

from sse2e import hfs_catalog


def _leaf_record(name: str, parent_cnid: int = 2) -> bytes:
    """A plausible HFS catalog leaf record: key length, reserved, key, then payload."""
    key = hfs_catalog.root_catalog_key(name, parent_cnid)
    return bytes([len(key), 0x00]) + key + b"\x00\x02" + b"BTFLDMGR" + b"\x40\x00"


def test_key_layout_is_parent_cnid_then_pascal_name():
    key = hfs_catalog.root_catalog_key("Desktop DB")
    assert key == b"\x00\x00\x00\x02\x0ADesktop DB"
    assert key[:4] == (2).to_bytes(4, "big")
    assert key[4] == len("Desktop DB")


def test_rejects_names_hfs_cannot_hold():
    with pytest.raises(ValueError):
        hfs_catalog.root_catalog_key("")
    with pytest.raises(ValueError):
        hfs_catalog.root_catalog_key("x" * 32)


def test_positive_control_the_detector_fires_on_a_real_record():
    image = b"\x00" * 4096 + _leaf_record("Desktop DB") + b"\x00" * 4096
    assert hfs_catalog.count_key_in_bytes(image, "Desktop DB") == 1


def test_repeated_key_in_an_index_node_is_counted_not_deduplicated():
    # A present file can legitimately count 2: the B-tree repeats the key in an
    # index node. Measured on e2e-apps.dsk (Desktop DB=2, Desktop DF=1), so the
    # contract is "count >= 1 means present", never "count == 1".
    image = _leaf_record("Desktop DB") + b"\xff" * 512 + _leaf_record("Desktop DB")
    assert hfs_catalog.count_key_in_bytes(image, "Desktop DB") == 2


def test_negative_control_bare_text_is_not_a_catalog_record():
    # The whole point of anchoring on the parent CNID: the name appearing as loose
    # text (a resource, a log line, a path inside a document) must not count.
    image = b"some data Desktop DB more data" * 32
    assert hfs_catalog.count_key_in_bytes(image, "Desktop DB") == 0


def test_negative_control_same_name_under_a_different_parent_is_not_the_root():
    image = _leaf_record("Desktop DB", parent_cnid=17)
    assert hfs_catalog.count_key_in_bytes(image, "Desktop DB") == 0
    assert hfs_catalog.count_key_in_bytes(image, "Desktop DB", parent_cnid=17) == 1


def test_desktop_database_needs_both_files(tmp_path):
    both = tmp_path / "both.img"
    both.write_bytes(_leaf_record("Desktop DB") + _leaf_record("Desktop DF"))
    assert hfs_catalog.desktop_database(both).present

    only_db = tmp_path / "only_db.img"
    only_db.write_bytes(_leaf_record("Desktop DB"))
    result = hfs_catalog.desktop_database(only_db)
    assert not result.present
    assert (result.desktop_db, result.desktop_df) == (1, 0)


def test_missing_or_empty_image_cannot_measure_and_never_reads_as_zero(tmp_path):
    with pytest.raises(hfs_catalog.CatalogUnreadable):
        hfs_catalog.count_key_in_image(tmp_path / "nope.img", "Desktop DB")

    empty = tmp_path / "empty.img"
    empty.write_bytes(b"")
    with pytest.raises(hfs_catalog.CatalogUnreadable):
        hfs_catalog.count_key_in_image(empty, "Desktop DB")
