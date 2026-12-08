"""Offline host preparation checks using synthetic publisher archives."""

import hashlib
import subprocess
import sys
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

from sheeplib import classic_software as classic  # noqa: E402

pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="requires macOS forks and Finder info")

ARCHIVE = b"synthetic publisher download"
SUPPORT_FINDER_INFO = bytes.fromhex("5445585474747874") + bytes(24)


def write_classic_file(path, finder_info):
    path.write_bytes(b"data fork")
    (path / "..namedfork" / "rsrc").write_bytes(b"resource fork")
    subprocess.run(["/usr/bin/xattr", "-wx", "com.apple.FinderInfo", finder_info.hex(), path],
                   check=True, timeout=10)


@pytest.fixture
def archives(monkeypatch):
    packages = tuple(replace(package, sha256=hashlib.sha256(ARCHIVE).hexdigest())
                     for package in classic.PACKAGES)
    monkeypatch.setattr(classic, "PACKAGES", packages)
    monkeypatch.setattr(classic.software_stage, "_require", lambda _: "fake-unar")

    def unpack(archive, into):
        package = next(package for package in packages if package.url.endswith("/" + archive.name))
        folder = into / package.folder
        folder.mkdir()
        write_classic_file(folder / package.app, package.finder_identity + bytes(24))
        for item in package.support:
            if item in {"Edges", "Plug-Ins"}:
                (folder / item).mkdir()
                write_classic_file(folder / item / "Support", SUPPORT_FINDER_INFO)
                (folder / item / ".DS_Store").touch()
            else:
                (folder / item).touch()
        (folder / ".DS_Store").touch()
        for item in ("TWAIN Support for Classic MacOS", "Goodies"):
            (folder / item).mkdir()
            (folder / item / "Installer").touch()
        return folder

    download = mock.Mock(side_effect=lambda url, destination: destination.write_bytes(ARCHIVE))
    monkeypatch.setattr(classic.catalog, "_download", download)
    monkeypatch.setattr(classic.software_stage, "_unpack", mock.Mock(side_effect=unpack))
    return download, classic.software_stage._unpack


def test_prepared_index_curation_and_forks(tmp_path, archives):
    destination = tmp_path / "Classic Software"
    assert classic.prepare(destination) == destination
    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert len(rows) == 2
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index", "GraphicConverter US Classic", "Audion 3.0.2a 9"}
    for row, package, supporting_folder in zip(rows, classic.PACKAGES, ("Edges", "Plug-Ins")):
        selected, kind, basename, title, credit, description = row.split("|")
        assert (selected, kind, title, credit) == ("1", "app", package.title, package.credit)
        assert 0 < len(basename.encode("mac_roman")) <= 31
        assert all(separator not in basename for separator in "/:\\")
        assert description
        folder = destination / basename
        assert {file.name for file in folder.iterdir()} == {package.app, *package.support}
        assert not list(folder.rglob(".DS_Store"))
        for file, finder_info in ((folder / package.app, package.finder_identity + bytes(24)),
                                  (folder / supporting_folder / "Support", SUPPORT_FINDER_INFO)):
            assert file.read_bytes() == b"data fork"
            assert (file / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
            assert classic.software_stage._finder_info(file) == finder_info

    assert [call.args[0] for call in archives[0].call_args_list] == [
        "https://www.lemkesoft.org/files/old_gc/gc595usclassic.sit",
        "https://download.panic.com/audion/Audion%203.0.2%209.sit.bin",
    ]
    with pytest.raises(FileExistsError):
        classic.prepare(destination)
    assert archives[0].call_count == 2
    assert list(tmp_path.iterdir()) == [destination]


def test_checksum_failure_cleans_private_workspace_and_allows_retry(tmp_path, archives):
    destination = tmp_path / "Classic Software"
    download, unpack = archives
    good_download = download.side_effect
    download.side_effect = lambda url, path: path.write_bytes(b"changed publisher archive")
    with pytest.raises(classic.catalog.CatalogError, match="checksum mismatch"):
        classic.prepare(destination)
    unpack.assert_not_called()
    assert not list(tmp_path.iterdir())
    download.side_effect = good_download
    assert classic.prepare(destination).is_dir()


def test_missing_metadata_in_second_package_never_publishes_first(tmp_path, archives, monkeypatch):
    destination = tmp_path / "Classic Software"
    fork_bytes = classic.software_stage._resource_fork_bytes
    monkeypatch.setattr(classic.software_stage, "_resource_fork_bytes",
                        lambda path: 0 if path.name == "Audion 3" else fork_bytes(path))
    with pytest.raises(classic.software_stage.StageError, match=r"Audion.*resource fork"):
        classic.prepare(destination)
    assert archives[1].call_count == 2
    assert not list(tmp_path.iterdir())


def test_racing_empty_destination_is_not_replaced(tmp_path, archives, monkeypatch):
    destination = tmp_path / "Classic Software"
    publish = classic._publish

    def race(payload, target):
        target.mkdir()
        publish(payload, target)

    monkeypatch.setattr(classic, "_publish", race)
    with pytest.raises(FileExistsError):
        classic.prepare(destination)
    assert list(tmp_path.iterdir()) == [destination]
    assert not list(destination.iterdir())


def test_cli_refuses_existing_destination(tmp_path):
    result = subprocess.run([sys.executable, "-m", "sheeplib.classic_software", "prepare", tmp_path],
                            capture_output=True, text=True, cwd=TOOLS, timeout=10)
    assert result.returncode == 1
    assert "destination already exists" in result.stderr
