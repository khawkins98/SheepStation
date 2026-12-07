import os
import shutil
import sys
from contextlib import closing
from pathlib import Path

import pytest

TOOLS = Path(__file__).parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

from sheeplib import media  # noqa: E402
from sheeplib import software_stage  # noqa: E402
from ns_hfs_disk_receipt import Extent, Fork, Reader, parse_apm, select_volume  # noqa: E402

needs_hfsutils = pytest.mark.skipif(sys.platform != "darwin", reason="native HFS+ requires macOS")

# These two HFS+ implementation directories appear in the raw catalog but
# are hidden by the mounted filesystem. Unexpected entries beneath them still fail.
HFS_PRIVATE_DIRECTORIES = {"/\0\0\0\0HFS+ Private Data", "/.HFS+ Private Directory Data\r"}


def _staged_payload(image):
    # The real builder already mounts the private image to copy the files.
    # Verify the finished catalog and data forks without attaching it again.
    with closing(Reader(image)) as reader:
        _, volume, _ = select_volume(reader, parse_apm(reader))
        payload = {}
        for item in volume.catalog_inventory():
            path = item["path"]
            # DiskImages may leave FSEvents metadata from the builder's mount.
            if (path in ("/", "/.fseventsd") or path.startswith("/.fseventsd/")
                    or (path in HFS_PRIVATE_DIRECTORIES and item["type"] == "folder")):
                continue
            data = item["dataFork"]
            payload[path] = None if data is None else volume.read_fork(
                Fork(data["size"], data["totalBlocks"], [Extent(*span) for span in data["extents"]]),
                path,
            )
        return payload


def test_plan_volume_bytes_leaves_headroom_and_is_block_aligned(tmp_path):
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "App").write_bytes(b"x" * 100_000)

    size = software_stage.plan_volume_bytes(payload)

    assert size % 512 == 0
    assert size > 100_000


@pytest.mark.parametrize("payload_bytes", [100_000, 6_500_000, 6_501_000, 7_050_245])
def test_plan_volume_bytes_is_a_whole_number_of_cd_sectors(tmp_path, payload_bytes):
    # #2301: staged images are inserted as CDs, and the optical preflight
    # refuses anything that is not a 2,048-byte multiple. 7,050,245 is the
    # ev-override archive whose 512-aligned plan (7,606,784) was refused.
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "App").write_bytes(b"x" * payload_bytes)

    size = software_stage.plan_volume_bytes(payload)

    assert size % 2048 == 0
    assert size > payload_bytes


def test_plan_volume_bytes_rejects_a_missing_source(tmp_path):
    with pytest.raises(software_stage.StageError):
        software_stage.plan_volume_bytes(tmp_path / "nope")


def test_plan_volume_bytes_refuses_a_symlink_escaping_the_tree(tmp_path):
    # plan_volume_bytes() now walks via install-hfs-tree.py's shared
    # _walk_tree() instead of a bare source.rglob("*") -- before this, it
    # silently FOLLOWED a valid symlink (counting the target's size into the
    # estimate) with no refusal at all; only install()'s later _inventory()
    # caught it. Refuse here too, at the first point this source is walked.
    secret = tmp_path / "secret.txt"
    secret.write_bytes(b"x" * 999)
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "readme.txt").symlink_to(secret)

    with pytest.raises(ValueError, match="symlink"):
        software_stage.plan_volume_bytes(payload)


def test_plan_volume_bytes_refuses_a_broken_symlink(tmp_path):
    # Regression: a BROKEN symlink (dangling target -- a routine R4-class
    # trigger, e.g. an archive shipping a reference to a file it never
    # actually included) has is_dir()/is_file() both False, so a bare
    # source.rglob("*") walk silently skipped it -- neither counted nor
    # refused. The shared _walk_tree() checks is_symlink() BEFORE
    # is_dir()/is_file(), so a broken symlink is refused with the same
    # clear message as any other symlink, not silently ignored.
    payload = tmp_path / "src"
    payload.mkdir()
    target = payload / "gone.txt"
    target.write_bytes(b"temporary")
    link = payload / "readme.txt"
    link.symlink_to(target)
    target.unlink()

    with pytest.raises(ValueError, match="symlink"):
        software_stage.plan_volume_bytes(payload)


@pytest.mark.parametrize("volume_bytes,expected_bs", [
    (1024, 512),                     # tiny volume: minimum block size
    (65535 * 512, 512),              # exactly one block's worth of sectors
    (65535 * 512 + 1, 1024),         # one sector over: needs a second block tier
    (65535 * 512 * 16, 512 * 16),    # 16 tiers of sectors -> 16 * 512-byte blocks
])
def test_hfs_allocation_block_size_matches_the_65535_block_bitmap_limit(volume_bytes, expected_bs):
    # HFS's allocation bitmap is 16-bit (at most 65535 blocks), so hformat
    # must pick bs = 512 * ceil(volume_sectors / 65535) -- pin the formula
    # directly against known crossing points.
    assert software_stage._hfs_allocation_block_size(volume_bytes) == expected_bs


def test_plan_volume_bytes_accounts_for_the_real_hfs_block_size_above_600mb(tmp_path):
    # Regression: PER_FORK_OVERHEAD_BYTES (8 KiB) alone stops covering HFS's
    # real allocation block size once a volume passes roughly 600 MB --
    # HFS's 16-bit allocation bitmap forces bs = 512 * ceil(sectors / 65535)
    # to grow past any flat per-fork constant for a large enough volume,
    # the same shape of under-allocation bug fixed for many small files,
    # just at the opposite end of the size range. One large SPARSE file
    # (no real disk space consumed -- st_size is logical, not physical)
    # exercises this without needing tens of thousands of real files.
    payload = tmp_path / "src"
    payload.mkdir()
    big = payload / "Big"
    with big.open("wb") as fh:
        fh.seek(700 * 1024 * 1024 - 1)
        fh.write(b"\0")

    size = software_stage.plan_volume_bytes(payload)
    bs = software_stage._hfs_allocation_block_size(size)

    # The fixture must actually land in the >8 KiB block-size regime, or
    # this test is not exercising the regression at all.
    assert bs > software_stage.PER_FORK_OVERHEAD_BYTES, (
        "test fixture too small to exercise the >8 KiB block-size regime")
    # The planned volume must reserve at least the real block size for this
    # file's fork -- an under-allocated plan here is exactly last time's bug.
    assert size >= 700 * 1024 * 1024 + bs


@needs_hfsutils
@pytest.mark.host_integration
def test_build_succeeds_with_many_small_files_that_would_blow_a_flat_headroom(tmp_path):
    """Red-team regression: HFS charges at least one allocation block PER FORK
    PER FILE, plus catalog/extents B-tree growth per entry -- costs a flat,
    one-time HEADROOM_BYTES cannot represent. Measured: 3000x 100-byte files
    (300 KB payload) planned an 824,320-byte volume under the old formula and
    hcopy failed partway through with the volume full -- an ordinary shape for
    classic-Mac software (a game's data folder, a font set, an unstuffed
    System Folder), not a rare edge. This reproduces the same failure mode at
    a smaller, test-suite-friendly N=1200.

    Reproduces the OLD formula LITERALLY (a fixed HEADROOM_BYTES, zero
    per-fork/per-entry accounting) rather than by zeroing the current
    module's PER_FORK_OVERHEAD_BYTES/PER_ENTRY_OVERHEAD_BYTES constants:
    plan_volume_bytes() now ALSO derives a minimum per-fork charge from the
    real HFS allocation block size (Important 2 in the red-team follow-up),
    so zeroing those constants no longer reproduces the old under-allocation
    -- max(0, real_block_size) still charges something. Only a literal
    reimplementation of the old flat formula demonstrates the old bug."""
    payload = tmp_path / "src"
    payload.mkdir()
    for i in range(1200):
        (payload / f"f{i:05d}.txt").write_bytes(b"x" * 100)

    old_size = sum(p.stat().st_size for p in payload.rglob("*") if p.is_file())
    old_size += 512 * 1024   # the old flat HEADROOM_BYTES
    old_size = max(old_size, 800 * 1024)   # the old MIN_VOLUME_BYTES
    old_size = ((old_size + 512 - 1) // 512) * 512

    output = tmp_path / "many.img"
    software_stage.build_image_from_directory(payload, output, volume_name="Many")
    assert media.inspect(output).kind == "apm-hfsplus-data"

    new_output = tmp_path / "new.img"
    software_stage.build_image_from_directory(payload, new_output, volume_name="Many")
    assert new_output.is_file()


@needs_hfsutils
@pytest.mark.host_integration
def test_build_produces_an_inspectable_data_volume(tmp_path):
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "ReadMe").write_bytes(b"hello")

    output = tmp_path / "out.img"
    software_stage.build_image_from_directory(payload, output, volume_name="Software")

    info = media.inspect(output)
    assert info.kind == "apm-hfsplus-data"
    assert info.volume == "Software"


@needs_hfsutils
@pytest.mark.host_integration
def test_build_preserves_a_resource_fork(tmp_path):
    payload = tmp_path / "src"
    payload.mkdir()
    app = payload / "App"
    app.write_bytes(b"data-fork")
    # macOS CPython has no os.setxattr; write the resource fork the way the
    # rest of this codebase does, through the ..namedfork/rsrc pseudo-file.
    Path(f"{app}/..namedfork/rsrc").write_bytes(b"RESOURCE-FORK-BYTES")

    output = tmp_path / "out.img"
    software_stage.build_image_from_directory(payload, output, volume_name="Software")

    # The fork must be present somewhere in the produced volume; a lost fork
    # yields an image that mounts perfectly and holds a dead application.
    assert b"RESOURCE-FORK-BYTES" in output.read_bytes()


@needs_hfsutils
def test_build_refuses_a_symlink_that_escapes_the_source_tree(tmp_path):
    """Regression pin for the red-team-proven exfiltration: unar preserves
    symlink entries from an archive verbatim, and _inventory() used to
    classify with path.is_file(), which FOLLOWS the link. A source tree
    containing `readme.txt -> <host file outside the tree>` used to build
    successfully with the target's bytes embedded in the output image --
    a crafted archive containing a symlink to e.g. ~/.ssh/id_rsa would stage
    those bytes straight into a guest-mountable, persisted image. The fix
    must refuse the build outright rather than silently following the link."""
    secret = tmp_path / "secret.txt"
    secret.write_bytes(b"SECRET-BYTES-OUTSIDE-THE-SOURCE-TREE")
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "readme.txt").symlink_to(secret)

    output = tmp_path / "out.img"
    with pytest.raises(ValueError, match="symlink"):
        software_stage.build_image_from_directory(payload, output, volume_name="Software")

    # No partial/complete output should exist, and the secret bytes must
    # never have made it onto the built volume.
    assert not output.exists()


@needs_hfsutils
@pytest.mark.host_integration
def test_build_places_files_at_the_volume_root_not_a_wrapper_folder(tmp_path):
    """#task-10 regression: install-hfs-tree.py used to always nest the tree one
    level deep under a folder named after the volume, so a single-item title
    mounted a volume whose only visible root item was a folder with the SAME
    name as the volume, hiding the actual application. A mounting volume that
    buries its own application is exactly the kind of "looks fine, is dead"
    failure this pipeline exists to catch (docs/superpowers/sdd/.../task-10)."""
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "App").write_bytes(b"hello")

    output = tmp_path / "out.img"
    software_stage.build_image_from_directory(payload, output, volume_name="Software")

    staged = _staged_payload(output)
    assert sorted(staged) == ["/App"], (
        f"expected the payload at the volume root, got {sorted(staged)!r} -- a wrapper "
        "folder means Finder navigation (and type-to-select) misses the app entirely"
    )
    assert staged["/App"] == b"hello"


@needs_hfsutils
@pytest.mark.host_integration
def test_build_places_a_subdirectory_at_the_root_not_nested_under_the_volume(tmp_path):
    """A multi-file/subfolder source (the common case -- most catalogue titles unpack to
    several files and folders, not one bare file) must land its own top-level entries at
    the volume root too, not one level under an extra folder named after the volume."""
    payload = tmp_path / "src"
    (payload / "Data").mkdir(parents=True)
    (payload / "App").write_bytes(b"hello")
    (payload / "Data" / "Resource").write_bytes(b"world")

    output = tmp_path / "out.img"
    software_stage.build_image_from_directory(payload, output, volume_name="Software")

    assert _staged_payload(output) == {"/App": b"hello", "/Data": None, "/Data/Resource": b"world"}
