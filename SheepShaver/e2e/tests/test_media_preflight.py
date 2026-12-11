"""Offline tests for the e2e stale-ATA-driver refusal (#70 stage 3). Synthetic images only."""
from __future__ import annotations

import hashlib
from pathlib import Path

import pytest

from sse2e import journey, media_preflight, session

import apm  # noqa: E402  (tools dir is on sys.path via sse2e.session)
import ata_driver  # noqa: E402
from sheeplib import media  # noqa: E402


def _bare_hfs(blocks: int = 12) -> bytes:
    out = bytearray(blocks * apm.BS)
    out[0:2] = apm.LK.to_bytes(2, "big")
    mdb = 2 * apm.BS
    out[mdb:mdb + 2] = apm.BD.to_bytes(2, "big")
    out[mdb + 0x24] = 4
    out[mdb + 0x25:mdb + 0x29] = b"Test"
    out[mdb + 0x5C:mdb + 0x60] = (42).to_bytes(4, "big")
    return bytes(out)


def _historical_disk(path: Path) -> str:
    """Write a checksum-valid generated disk with a non-current driver; return its sha256."""
    disk = bytearray(apm.wrap_hfs_with_driver(_bare_hfs(), ata_driver.driver_image()))
    driver = apm.parse_drivers(disk)[0]
    at = driver.block * apm.BS
    disk[at + driver.size_bytes - 1] = 0x5A
    _count, parts = apm.parse(bytes(disk))
    idx = next(p.idx for p in parts if p.type == "Apple_Driver_ATA")
    apm.set_driver_boot_fields(disk, idx, boot_size=driver.size_bytes,
                               cksum=apm.boot_cksum(disk[at:at + driver.size_bytes]),
                               processor="68000")
    path.write_bytes(disk)
    return hashlib.sha256(bytes(disk[at:at + driver.size_blocks * apm.BS])).hexdigest()


@pytest.fixture
def stale_disk(tmp_path, monkeypatch):
    path = tmp_path / "bench.dsk"
    digest = _historical_disk(path)
    monkeypatch.setattr(media, "REFRESHABLE_DRIVER_SHA256", frozenset({digest}))
    monkeypatch.delenv(media_preflight.ALLOW_ENV, raising=False)
    return path


def test_stale_driver_is_refused_with_copy_only_remedy(stale_disk):
    before = stale_disk.read_bytes()
    with pytest.raises(media_preflight.StaleDriverMedia) as caught:
        media_preflight.check_ata_driver(stale_disk)
    assert "pre-#526" in str(caught.value)
    assert f"-o '{stale_disk.with_name('bench-drv526.dsk')}'" in str(caught.value)
    assert stale_disk.read_bytes() == before


def test_allow_env_downgrades_refusal_to_a_named_line(stale_disk, monkeypatch, capsys):
    monkeypatch.setenv(media_preflight.ALLOW_ENV, "1")
    state = media_preflight.check_ata_driver(stale_disk)
    assert state.state == media.DRIVER_STALE
    assert "STALE-ALLOWED" in capsys.readouterr().err


def test_current_unknown_unmanaged_and_absent_pass(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(media, "REFRESHABLE_DRIVER_SHA256", frozenset())
    current = tmp_path / "current.dsk"
    current.write_bytes(apm.wrap_hfs_with_driver(_bare_hfs(), ata_driver.driver_image()))
    assert media_preflight.check_ata_driver(current).state == media.DRIVER_CURRENT
    unknown = tmp_path / "unknown.dsk"
    _historical_disk(unknown)
    assert media_preflight.check_ata_driver(unknown).state == media.DRIVER_UNKNOWN_GENERATED
    assert "unlisted" in capsys.readouterr().err
    bare = tmp_path / "bare.hfs"
    bare.write_bytes(_bare_hfs())
    assert media_preflight.check_ata_driver(bare).state == media.DRIVER_UNMANAGED
    assert media_preflight.check_ata_driver(tmp_path / "nope.dsk").state == media.DRIVER_ABSENT


def test_workload_media_build_refuses_before_grafting(stale_disk, tmp_path, monkeypatch):
    calls = []
    monkeypatch.setattr(journey.subprocess, "run", lambda *a, **k: calls.append(a))
    with pytest.raises(media_preflight.StaleDriverMedia):
        journey.build_workload_media(tmp_path / "out.dsk", tmp_path / "apps.dsk",
                                     boot_disk=stale_disk, apm_tool=Path("/bin/false"))
    assert calls == []


def test_slot_runner_refuses_stale_media_before_launch(stale_disk, tmp_path, monkeypatch):
    launched = []
    monkeypatch.setattr(session.subprocess, "Popen", lambda *a, **k: launched.append(a))
    runner = session.SlotRunner.__new__(session.SlotRunner)
    runner.media = stale_disk
    with pytest.raises(media_preflight.StaleDriverMedia):
        runner.start()
    assert launched == []


def test_default_workload_boot_disk_is_the_refreshed_copy():
    assert journey.DEFAULT_BOOT_922.name == "macos922-bench-ata-drv526.dsk"
