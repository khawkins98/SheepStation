import shutil
import struct
import subprocess
import sys
import time
import zipfile
from pathlib import Path

import pytest

TOOLS = Path(__file__).parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import apm  # noqa: E402
from sheeplib import media  # noqa: E402
from sheeplib import software_stage  # noqa: E402

BS = 512

needs_hfsutils = pytest.mark.skipif(
    shutil.which("hformat") is None or shutil.which("hcopy") is None,
    reason="hfsutils not installed",
)

needs_unar = pytest.mark.skipif(
    shutil.which("unar") is None,
    reason="unar not installed",
)


# RESOURCE RACE, not a defect in the code under test: macOS hdiutil can fail a perfectly
# valid `convert` with "Resource busy" while another process (another agent's boot, or
# diskarbitrationd settling a just-detached image) holds the DiskImages helper. The
# failure passes when the test is re-run alone. Retrying ONLY that exact message, a
# bounded number of times, keeps every assertion in the tests below: a genuinely bad
# image still fails on its first attempt because its error text is different.
HDIUTIL_BUSY = "Resource busy"
HDIUTIL_ATTEMPTS = 5
_REAL_RUN = subprocess.run   # captured before any test patches subprocess.run


def _hdiutil_retry(run, argv, **kwargs):
    for attempt in range(1, HDIUTIL_ATTEMPTS + 1):
        result = run(argv, **kwargs)
        failed = result.returncode != 0
        busy = failed and HDIUTIL_BUSY in ((result.stdout or "") + (result.stderr or ""))
        if not busy or attempt == HDIUTIL_ATTEMPTS:
            return result
        time.sleep(2 * attempt)


@pytest.fixture
def hdiutil_busy_retry(monkeypatch):
    """Route software_stage's `hdiutil convert` through the bounded busy retry."""
    def run(argv, **kwargs):
        if str(argv[0]).endswith("hdiutil"):
            return _hdiutil_retry(_REAL_RUN, argv, **kwargs)
        return _REAL_RUN(argv, **kwargs)

    monkeypatch.setattr(software_stage.subprocess, "run", run)


def _bare_hfs(blocks: int = 8, name: str = "Payload") -> bytes:
    body = bytearray(blocks * BS)
    struct.pack_into(">H", body, 2 * BS, apm.BD)
    encoded = name.encode("latin1")
    body[2 * BS + 0x24] = len(encoded)
    body[2 * BS + 0x25:2 * BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def test_classify_directory(tmp_path):
    (tmp_path / "folder").mkdir()
    assert software_stage.classify_input(tmp_path / "folder") == "directory"


@pytest.mark.parametrize("suffix", [".sit", ".hqx", ".zip", ".sea"])
def test_classify_archive(tmp_path, suffix):
    path = tmp_path / f"title{suffix}"
    path.write_bytes(b"not really an archive")
    assert software_stage.classify_input(path) == "archive"


def test_classify_bare_hfs(tmp_path):
    path = tmp_path / "volume.img"
    path.write_bytes(_bare_hfs())
    assert software_stage.classify_input(path) == "bare-hfs"


def test_dmg_is_not_an_archive_even_with_a_raw_apm_prefix(tmp_path):
    path = tmp_path / "Disc.DMG"
    path.write_bytes(apm.wrap_hfs_data_only(_bare_hfs(), name="Disc"))
    assert software_stage.classify_input(path) == "disk-image"


def test_cache_key_distinguishes_dmg_decode_from_raw_copy(tmp_path):
    data = apm.wrap_hfs_data_only(_bare_hfs(), name="Disc")
    raw, dmg, relocated = (tmp_path / name for name in ("Disc.img", "Disc.dmg", "Copy.dmg"))
    for path in (raw, dmg, relocated):
        path.write_bytes(data)
    assert software_stage.classify_input(raw) == "media"
    assert software_stage.classify_input(dmg) == "disk-image"
    assert software_stage.source_key(dmg) != software_stage.source_key(raw)
    assert software_stage.source_key(dmg) == software_stage.source_key(relocated)


@pytest.mark.skipif(not Path("/usr/bin/hdiutil").is_file(), reason="requires macOS")
@pytest.mark.parametrize("image_format", ["UDRO", "UDZO"])
@pytest.mark.host_integration
def test_normalize_decodes_real_dmg_sectors_without_unar(tmp_path, image_format, monkeypatch,
                                                         hdiutil_busy_retry):
    raw = tmp_path / "source.img"
    raw.write_bytes(apm.wrap_hfs_data_only(_bare_hfs(1600, name="DMGPayload"), name="DMGPayload"))
    dmg = tmp_path / "Disc.dmg"
    made = _hdiutil_retry(_REAL_RUN, ["/usr/bin/hdiutil", "convert", str(raw), "-format",
                                           image_format, "-o", str(dmg)],
                          capture_output=True, text=True)
    assert made.returncode == 0, made.stdout + made.stderr

    def no_unpack(*args):
        pytest.fail("disk images must not be sent to unar")

    monkeypatch.setattr(software_stage, "_unpack", no_unpack)
    output = tmp_path / "normalized.img"
    before = dmg.read_bytes()
    software_stage.normalize(dmg, output)

    assert media.inspect(output).volume == "DMGPayload"
    assert output.read_bytes() == raw.read_bytes()
    assert output.stat().st_size % software_stage.IMAGE_ALIGN_BYTES == 0
    assert dmg.read_bytes() == before


@pytest.mark.skipif(not Path("/usr/bin/hdiutil").is_file(), reason="requires macOS")
@pytest.mark.host_integration
def test_normalize_refuses_invalid_dmg_without_publishing_output(tmp_path, hdiutil_busy_retry):
    source = tmp_path / "broken.dmg"
    source.write_bytes(b"not a disk image")
    output = tmp_path / "out.img"
    with pytest.raises(software_stage.StageError, match="could not convert disk image"):
        software_stage.normalize(source, output)
    assert not output.exists()


def test_normalize_rejects_decoded_dmg_without_classic_media(tmp_path, monkeypatch):
    source = tmp_path / "Other.dmg"
    source.write_bytes(b"container")
    output = tmp_path / "out.img"
    converted_paths = []

    def convert_to_unsupported_media(argv, **kwargs):
        # Positive control: conversion succeeded and produced bytes, but that
        # alone must never publish unsupported media to the stage cache.
        converted = Path(argv[-1])
        converted.write_bytes(bytes(4096))
        converted_paths.append(converted)
        return subprocess.CompletedProcess(argv, 0, "", "")

    monkeypatch.setattr(software_stage.subprocess, "run", convert_to_unsupported_media)
    with pytest.raises(software_stage.StageError,
                       match="Other.dmg contains no supported classic Mac media"):
        software_stage.normalize(source, output)
    assert len(converted_paths) == 1
    assert not converted_paths[0].exists()
    assert not output.exists()


def test_classify_rejects_an_unknown_input(tmp_path):
    path = tmp_path / "mystery.xyz"
    path.write_bytes(b"\x00" * 4096)
    with pytest.raises(software_stage.StageError):
        software_stage.classify_input(path)


@needs_hfsutils
def test_normalize_rewraps_a_bare_hfs_volume(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs(name="Payload"))
    output = tmp_path / "out.img"

    software_stage.normalize(source, output)

    info = media.inspect(output)
    assert info.kind == "apm-hfs-data"
    assert info.volume == "Payload"


@needs_hfsutils
def test_normalize_passes_valid_media_through_byte_identically(tmp_path):
    source = tmp_path / "already.img"
    source.write_bytes(apm.wrap_hfs_data_only(_bare_hfs(name="Ready"), name="Ready"))
    output = tmp_path / "out.img"

    software_stage.normalize(source, output)

    assert output.read_bytes() == source.read_bytes()


@needs_hfsutils
@needs_unar
@pytest.mark.host_integration
def test_normalize_unpacks_and_stages_a_real_zip_archive(tmp_path):
    """The headline use case: drop an archive on the tool, get mountable media.

    Exercises the real `unar` unpack, not just classify_input's suffix check.
    """
    archive = tmp_path / "Title.zip"
    with zipfile.ZipFile(archive, "w") as zf:
        zf.writestr("Title/READ ME.txt", "hello from the archive\n")
    output = tmp_path / "out.img"

    software_stage.normalize(archive, output, volume_name="ZipPayload")

    info = media.inspect(output)
    assert info.kind == "apm-hfsplus-data"
    assert info.volume == "ZipPayload"


@needs_unar
def test_normalize_rejects_an_archive_that_unpacks_to_nothing(tmp_path):
    # A real, genuinely empty zip: unar exits 0 and extracts no entries at
    # all, which is the actual shape _unpack's "unpacked to nothing" guards
    # against -- more reliable than trying to coax unar into discarding a
    # non-empty archive's contents.
    archive = tmp_path / "empty.zip"
    with zipfile.ZipFile(archive, "w"):
        pass
    output = tmp_path / "out.img"

    with pytest.raises(software_stage.StageError, match="unpacked to nothing"):
        software_stage.normalize(archive, output)


@needs_unar
def test_unpack_returns_the_single_wrapper_directory(tmp_path):
    archive = tmp_path / "Wrapped.zip"
    with zipfile.ZipFile(archive, "w") as zf:
        zf.writestr("Wrapped/one.txt", "one")
        zf.writestr("Wrapped/two.txt", "two")
    into = tmp_path / "unpack-a"
    into.mkdir()

    result = software_stage._unpack(archive, into)

    assert result == into / "Wrapped"
    assert sorted(p.name for p in result.iterdir()) == ["one.txt", "two.txt"]


@needs_unar
def test_unpack_returns_the_containing_directory_for_a_single_loose_file(tmp_path):
    # unar wraps an archive in its own containing directory whenever there is
    # more than one top-level entry (its own "-force-directory" default), so
    # a real archive with multiple loose files never actually reaches
    # _unpack's `into` with more than one entry -- unar has already wrapped
    # it, which is the single-wrapper-directory branch pinned above. The
    # `into`-itself branch is real for the one case unar does NOT wrap: a
    # single top-level file with no enclosing folder of its own.
    archive = tmp_path / "Loose.zip"
    with zipfile.ZipFile(archive, "w") as zf:
        zf.writestr("readme.txt", "a single loose file")
    into = tmp_path / "unpack-b"
    into.mkdir()

    result = software_stage._unpack(archive, into)

    assert result == into
    assert [p.name for p in result.iterdir()] == ["readme.txt"]
