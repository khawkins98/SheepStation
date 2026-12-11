import os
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


def test_classify_stages_an_unrecognised_regular_file_as_a_file(tmp_path):
    path = tmp_path / "mystery.xyz"
    path.write_bytes(b"\x00" * 4096)
    assert software_stage.classify_input(path) == "file"


def test_classify_still_rejects_a_missing_input(tmp_path):
    with pytest.raises(software_stage.StageError, match="no such file"):
        software_stage.classify_input(tmp_path / "absent")


def _set_finder_info(path: Path, type_creator: bytes) -> None:
    # macOS CPython has no os.setxattr; xattr(1) is how the rest of the tools write it.
    value = type_creator.ljust(32, b"\0")
    subprocess.run(["/usr/bin/xattr", "-wx", "com.apple.FinderInfo", value.hex(), str(path)],
                   check=True, timeout=30)


def _forked_file(path: Path, *, rsrc: bytes = b"CODE resources",
                 type_creator: bytes = b"APPLSStn") -> Path:
    path.write_bytes(b"data fork")
    Path(f"{path}/..namedfork/rsrc").write_bytes(rsrc)
    _set_finder_info(path, type_creator)
    return path


@pytest.mark.skipif(sys.platform != "darwin", reason="resource forks need macOS")
def test_cache_key_of_a_lone_file_covers_its_forks_and_name(tmp_path):
    first = _forked_file(tmp_path / "App")
    key = software_stage.source_key(first)

    Path(f"{first}/..namedfork/rsrc").write_bytes(b"other resources")
    assert software_stage.source_key(first) != key, "resource-fork edit must miss the cache"

    second = _forked_file(tmp_path / "App2", type_creator=b"APPLSStn")
    third = _forked_file(tmp_path / "App3", type_creator=b"TEXTttxt")
    os.utime(second, (1_700_000_000, 1_700_000_000))
    os.utime(third, (1_700_000_000, 1_700_000_000))
    assert software_stage.source_key(second) != software_stage.source_key(third), \
        "type/creator must be part of the key"


@pytest.mark.skipif(sys.platform != "darwin", reason="native HFS+ requires macOS")
@pytest.mark.host_integration
def test_normalize_stages_a_lone_file_with_its_forks_and_type_creator(tmp_path):
    """A lone classic file becomes a disc with that file at the root, forks intact.

    Read back from the finished catalog (the builder already mounted its private image to
    copy the file; this test does not attach it again)."""
    from contextlib import closing
    from ns_hfs_disk_receipt import Extent, Fork, Reader, parse_apm, select_volume

    source = _forked_file(tmp_path / "Marathon", rsrc=b"CODE 0 -- the application")
    output = tmp_path / "out.img"

    software_stage.normalize(source, output)

    info = media.inspect(output)
    assert info.kind == "apm-hfsplus-data"
    assert info.volume == "Marathon"
    with closing(Reader(output)) as reader:
        _, volume, _ = select_volume(reader, parse_apm(reader))
        files = [item for item in volume.catalog_inventory()
                 if item["type"] == "file" and item["parentCNID"] == 2]
        assert [item["name"] for item in files] == ["Marathon"]
        item = files[0]

        def read(fact):
            return volume.read_fork(Fork(fact["size"], fact["totalBlocks"],
                                         [Extent(*span) for span in fact["extents"]]), "Marathon")

        assert read(item["dataFork"]) == b"data fork"
        assert read(item["resourceFork"]) == b"CODE 0 -- the application"
        raw = item["recordSpan"].raw
        key_len = struct.unpack_from(">H", raw, 0)[0]
        value_at = 2 + key_len + (key_len & 1)
        # HFSPlusCatalogFile.userInfo (FInfo) starts 48 bytes into the record value.
        assert raw[value_at + 48:value_at + 56] == b"APPLSStn"


def test_classify_refuses_a_lone_symlink_before_reading_its_target(tmp_path):
    target = tmp_path / "secret.txt"
    target.write_bytes(b"outside")
    link = tmp_path / "Link"
    link.symlink_to(target)
    with pytest.raises(software_stage.StageError, match="link"):
        software_stage.classify_input(link)
    with pytest.raises(software_stage.StageError, match="link"):
        software_stage.source_key(link)


@pytest.mark.skipif(sys.platform != "darwin", reason="resource forks need macOS")
def test_copy_with_forks_refuses_a_symlink(tmp_path):
    target = _forked_file(tmp_path / "Real")
    link = tmp_path / "Link"
    link.symlink_to(target)
    with pytest.raises(software_stage.StageError, match="regular file"):
        software_stage._copy_file_with_forks(link, tmp_path / "out")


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
