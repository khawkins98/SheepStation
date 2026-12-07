"""Positive and negative controls for the HFS structural verifier.

The verifier is the instrument the #1012 coherence gate reads its verdict from,
and a checker that never fires proves nothing. It was written and exercised
during the coherence spike (17 mutation controls, all firing); these tests are
the standing subset that keeps it honest in CI, on a fixture built here.

A DIRECTORY LISTING IS NOT A VERIFICATION. The spike measured a volume that
listed eight plausible files, read them back with err=0, and stood at 141
structural violations. That is the whole reason this module exists rather than
a machfs walk -- and machfs cannot parse a damaged volume at all (B7), so it
cannot be the detector either.
"""
from __future__ import annotations

import struct
from pathlib import Path

import machfs
import pytest

import hfs_verify

# machfs writes VARIABLE-LENGTH catalog thread records; HFS wants a fixed 46
# bytes, and /sbin/fsck_hfs independently reports "Invalid thread record length"
# on the same fixture. That is a fixture-writer defect present before any
# experiment starts, so it is baselined -- and ONLY it.
QUIRKS = dict(baseline_quirks=True, altmdb_geometry_only=True)


@pytest.fixture()
def volume(tmp_path: Path) -> Path:
    vol = machfs.Volume()
    vol.name = "NS1012"
    for name, body in (("README.txt", b"writable volumes fixture\r"),
                       ("BIG.txt", b"B" * 40960),
                       ("SMALL.txt", b"s" * 700)):
        entry = machfs.File()
        entry.data = body
        entry.type = b"TEXT"
        entry.creator = b"ttxt"
        vol[name] = entry
    path = tmp_path / "fixture.img"
    path.write_bytes(vol.write(4 * 1024 * 1024, align=512,
                               desktopdb=False, bootable=False))
    return path


def codes(report) -> set[str]:
    return {line.split(":", 1)[0] for line in report.violations}


def test_negative_control_a_freshly_built_volume_is_clean(volume: Path):
    report = hfs_verify.verify(str(volume), **QUIRKS)
    assert report.ok, report.violations
    assert not report.unreadable


def test_negative_control_touching_a_mod_date_stays_clean(volume: Path):
    """A change that is NOT structural must not fire, or the positive controls
    below would only prove the checker complains about everything."""
    data = bytearray(volume.read_bytes())
    struct.pack_into(">I", data, 1024 + 6, 0xC0FFEE00)      # drLsMod
    volume.write_bytes(bytes(data))
    report = hfs_verify.verify(str(volume), **QUIRKS)
    assert report.ok, report.violations


def test_positive_control_a_wrong_free_block_count_fires(volume: Path):
    """The first thing a host write behind the guest's back breaks: the free
    count and the bitmap stop agreeing."""
    data = bytearray(volume.read_bytes())
    struct.pack_into(">H", data, 1024 + 34, 1)              # drFreeBks
    volume.write_bytes(bytes(data))
    report = hfs_verify.verify(str(volume), **QUIRKS)
    assert not report.ok
    assert "FREEBKS" in codes(report)


def test_positive_control_a_corrupt_mdb_signature_cannot_measure(volume: Path):
    """Damaged past parsing is reported as UNREADABLE, never as clean."""
    data = bytearray(volume.read_bytes())
    struct.pack_into(">H", data, 1024, 0x0000)              # drSigWord
    volume.write_bytes(bytes(data))
    report = hfs_verify.verify(str(volume), **QUIRKS)
    assert not report.ok
    assert report.unreadable or "MDB_SIG" in codes(report)


def test_positive_control_alternate_mdb_geometry_drift_fires(volume: Path):
    """The alternate MDB is the cheapest witness that a rewrite went wrong; only
    its dynamic fields are baselined, geometry still counts."""
    data = bytearray(volume.read_bytes())
    alt = len(data) - 1024                                  # alternate MDB block
    struct.pack_into(">H", data, alt + 18, 0x1234)          # drNmAlBlks
    volume.write_bytes(bytes(data))
    report = hfs_verify.verify(str(volume), **QUIRKS)
    assert not report.ok
    assert "ALTMDB" in codes(report)


def test_an_empty_image_is_unreadable_not_clean(tmp_path: Path):
    empty = tmp_path / "empty.img"
    empty.write_bytes(b"")
    report = hfs_verify.verify(str(empty), **QUIRKS)
    assert not report.ok
    assert report.unreadable
