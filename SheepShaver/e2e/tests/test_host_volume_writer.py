"""Why SheepStation writes to a writable volume with hfsutils and not with machfs.

This is the measurement behind a product decision (#1012), kept as a standing test
rather than a paragraph, because the failure it prevents is silent and deferred: it
would ship as "icons randomly disappear after copying a file in", with nothing in any
log connecting the two.

`machfs` is the obvious host-side HFS library, and the obvious way to add a file to an
image is read -> insert -> write back. Measured here:

  * machfs SILENTLY OMITS `Desktop DB` and `Desktop DF` from its catalog walk, so a
    write-back DELETES the guest's Desktop database and every custom icon and comment
    on the volume with it;
  * `machfs.Volume().read()` does not restore the volume name, so a write-back also
    RENAMES the user's disk to "Untitled" unless `.name` is set again by hand.

Both are asserted below as the negative control, and hfsutils -- what SheepStation
actually uses -- is asserted to do neither.

Detection is by RAW CATALOG-KEY SEARCH (`sse2e.hfs_catalog`), never by a machfs walk:
a machfs-based detector reports a confident ZERO for exactly the records this test is
about, which is how the trap stays invisible.
"""
from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

from sse2e import hfs_catalog

HFSUTILS = ["hformat", "hmount", "humount", "hcopy", "hls"]

pytestmark = pytest.mark.skipif(
    any(shutil.which(tool) is None for tool in HFSUTILS),
    reason="hfsutils is not installed on this host",
)


def _run(tool: str, args: list[str], home: Path) -> subprocess.CompletedProcess:
    return subprocess.run(
        [tool, *args],
        env={"HOME": str(home), "PATH": "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"},
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )


@pytest.fixture()
def volume(tmp_path: Path) -> tuple[Path, Path]:
    """A 16 MB flat HFS volume named "Work Disk", carrying a Desktop database.

    Flat rather than APM-wrapped because that is the shape the emulator-side gate
    measured the HLE .Disk driver against; the product's host writer handles both.
    """
    image = tmp_path / "work.dsk"
    home = tmp_path / "home"
    home.mkdir()
    image.write_bytes(b"\0" * (16 * 1024 * 1024))
    assert _run("hformat", ["-f", "-l", "Work Disk", str(image)], home).returncode == 0

    seed = tmp_path / "seed"
    seed.write_bytes(b"desktop database stand-in")
    assert _run("hmount", [str(image)], home).returncode == 0
    for name in ("Desktop DB", "Desktop DF", "Readme.txt"):
        assert _run("hcopy", ["-r", str(seed), f":{name}"], home).returncode == 0
    _run("humount", [], home)
    return image, home


def _volume_name(image: Path) -> str:
    """The MDB's drVN, read straight out of the bytes."""
    mdb = image.read_bytes()[1024:1536]
    length = mdb[36]
    return mdb[37 : 37 + length].decode("mac_roman")


def test_the_detector_can_answer_zero(tmp_path: Path) -> None:
    """A clean-verdict assertion below proves nothing unless this can fail."""
    empty = tmp_path / "empty.dsk"
    empty.write_bytes(b"\0" * (16 * 1024 * 1024))
    home = tmp_path / "home2"
    home.mkdir()
    assert _run("hformat", ["-f", "-l", "Blank", str(empty)], home).returncode == 0
    desktop = hfs_catalog.desktop_database(empty)
    assert not desktop.present, desktop.describe()


def test_hfsutils_write_keeps_the_desktop_database_and_the_volume_name(volume) -> None:
    image, home = volume
    before = hfs_catalog.desktop_database(image)
    assert before.present, before.describe()
    assert _volume_name(image) == "Work Disk"

    dropped = image.parent / "Notes.txt"
    dropped.write_bytes(b"hello from the host")
    assert _run("hmount", [str(image)], home).returncode == 0
    assert _run("hcopy", ["-r", str(dropped), ":Notes.txt"], home).returncode == 0
    listing = _run("hls", ["-l", ":"], home)
    _run("humount", [], home)

    assert "Notes.txt" in listing.stdout, listing.stdout
    after = hfs_catalog.desktop_database(image)
    assert after.present, f"the host write deleted the Desktop database: {after.describe()}"
    assert _volume_name(image) == "Work Disk", "the host write renamed the user's disk"


def test_a_whole_volume_rewrite_through_machfs_deletes_the_desktop_database(volume) -> None:
    """THE NEGATIVE CONTROL: what SheepStation must never do, and why.

    Deliberately written the way it would be written by someone reaching for the
    obvious library: read, insert, write back. Nothing here fails, warns, or drops a
    byte it noticed -- the records are simply not in the object machfs hands back.
    """
    machfs = pytest.importorskip("machfs")
    image, _home = volume
    assert hfs_catalog.desktop_database(image).present

    size = image.stat().st_size
    parsed = machfs.Volume()
    parsed.read(image.read_bytes())
    # The trap in one line: the records are in the image and not in the walk.
    assert "Desktop DB" not in parsed, "machfs behaviour changed -- re-take this measurement"

    entry = machfs.File()
    entry.data = b"hello from the host"
    entry.type = b"TEXT"
    entry.creator = b"ttxt"
    parsed["Notes.txt"] = entry
    image.write_bytes(parsed.write(size, align=512, desktopdb=False, bootable=False))

    after = hfs_catalog.desktop_database(image)
    assert not after.present, (
        "machfs no longer destroys the Desktop database on write-back. That would be "
        "good news, but this test is the evidence for a product decision -- re-take the "
        "measurement before relaxing it."
    )
    # And the second trap, in the same write.
    assert _volume_name(image) == "Untitled", (
        "machfs.Volume().read() did not drop the volume name this time -- re-measure"
    )
