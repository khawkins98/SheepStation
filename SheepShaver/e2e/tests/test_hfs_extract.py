"""Offline unit tests for ``sse2e.hfs_extract`` covering all caller contracts."""
from __future__ import annotations

import hashlib
import plistlib
from types import SimpleNamespace

import pytest

from sse2e import hfs_extract


def _install_fake_hfs(monkeypatch, entries, fork_data: dict[str, bytes] | None = None):
    state = {"closed": 0}
    data_map = dict(fork_data or {})

    class _FakeVol:
        def catalog_inventory(self):
            return list(entries)

        def read_fork(self, fork, _label):
            for entry in entries:
                df = entry["dataFork"]
                if df["size"] == fork.size and df["totalBlocks"] == fork.totalBlocks:
                    return data_map.get(entry["path"], b"x" * fork.size)
            return b"x" * fork.size

    class _FakeReader:
        def __init__(self, _img) -> None:
            pass

        def close(self) -> None:
            state["closed"] += 1

    monkeypatch.setattr(hfs_extract.hfsplus, "Reader", _FakeReader)
    monkeypatch.setattr(hfs_extract.hfsplus, "parse_apm", lambda _r: [])
    monkeypatch.setattr(hfs_extract.hfsplus, "select_volume", lambda _r, _p: (0, _FakeVol(), None))
    monkeypatch.setattr(hfs_extract.hfsplus, "Fork", lambda s, tb, ex: SimpleNamespace(size=s, totalBlocks=tb, extents=ex))
    monkeypatch.setattr(hfs_extract.hfsplus, "Extent", lambda a, c: (a, c))
    return state


def test_extract_saved_file_honors_folder_zero_byte_fork_and_found_0(tmp_path, monkeypatch):
    entries = [
        {
            "type": "file",
            "name": "Mail",
            "path": "/Applications (Mac OS 9)/Internet Utilities/Mail",
            "cnid": 21,
            "dataFork": {"size": 40, "totalBlocks": 1, "extentCoverage": "full", "extents": [(10, 1)]},
        },
        {
            "type": "file",
            "name": "Mail",
            "path": "/Desktop Folder/Mail",
            "cnid": 42,
            "dataFork": {"size": 0, "totalBlocks": 0, "extentCoverage": "full", "extents": []},
        },
    ]
    state = _install_fake_hfs(monkeypatch, entries, {"/Desktop Folder/Mail": b""})
    img = tmp_path / "disk.dsk"
    img.write_bytes(b"dsk")

    path, cnid, data, same = hfs_extract.extract_saved_file(img, "Mail")
    assert path == "/Desktop Folder/Mail"
    assert cnid == 42
    assert data == b""
    assert same == ["/Applications (Mac OS 9)/Internet Utilities/Mail", "/Desktop Folder/Mail"]
    assert state["closed"] == 1

    with pytest.raises(RuntimeError, match="found 0"):
        hfs_extract.extract_saved_file(img, "Missing.cwk")
    with pytest.raises(RuntimeError, match="found 0"):
        hfs_extract.extract_saved_file(img, "Mail", folder="/Applications (Mac OS 9)")


def test_extract_unique_data_file_skips_empty_aliases_and_refuses_extents_overflow(tmp_path, monkeypatch):
    entries = [
        {
            "type": "file",
            "name": "Note.txt",
            "path": "/System Folder/Recent Documents/Note.txt",
            "cnid": 11,
            "dataFork": {"size": 0, "totalBlocks": 0, "extentCoverage": "full", "extents": []},
        },
        {
            "type": "file",
            "name": "Note.txt",
            "path": "/Desktop Folder/Note.txt",
            "cnid": 12,
            "dataFork": {"size": 5, "totalBlocks": 1, "extentCoverage": "full", "extents": [(3, 1)]},
        },
    ]
    _install_fake_hfs(monkeypatch, entries, {"/Desktop Folder/Note.txt": b"hello"})
    img = tmp_path / "disk.dsk"
    img.write_bytes(b"dsk")

    path, data, same = hfs_extract.extract_unique_data_file(img, "Note.txt")
    assert path == "/Desktop Folder/Note.txt"
    assert data == b"hello"
    assert same == ["/Desktop Folder/Note.txt", "/System Folder/Recent Documents/Note.txt"]

    entries[1]["dataFork"]["extentCoverage"] = "partial"
    with pytest.raises(RuntimeError, match="extents-overflow"):
        hfs_extract.extract_unique_data_file(img, "Note.txt")


def test_extract_to_path_mp3_and_bounded_hdiutil_fallback(tmp_path, monkeypatch):
    entries = [
        {
            "type": "file",
            "name": "other.mp3",
            "path": "/Desktop Folder/other.mp3",
            "cnid": 50,
            "dataFork": {"size": 100, "totalBlocks": 1, "extentCoverage": "full", "extents": [(1, 1)]},
        },
        {
            "type": "file",
            "name": "AudionOut.mp3",
            "path": "/Desktop Folder/AudionOut.mp3",
            "cnid": 51,
            "dataFork": {"size": 4, "totalBlocks": 2, "extentCoverage": "partial", "extents": [(2, 1)]},
        },
    ]
    _install_fake_hfs(monkeypatch, entries)
    img = tmp_path / "clone.dsk"
    img.write_bytes(b"dsk")
    out_mp3 = tmp_path / "out.mp3"

    with pytest.raises(RuntimeError, match="no non-empty .mp3 file"):
        hfs_extract.extract_to_path(img, out_mp3, target_name="missing.mp3", candidate_suffix=".mp3")

    mounted_dir = tmp_path / "mnt"
    mounted_dir.mkdir()
    (mounted_dir / "AudionOut.mp3").write_bytes(b"ID3!")

    seen_calls: list[tuple[list[str], float | None]] = []

    def _fake_run(cmd, **kwargs):
        seen_calls.append((list(cmd), kwargs.get("timeout")))
        if cmd[1] == "attach":
            payload = plistlib.dumps(
                {"system-entities": [{"mount-point": str(mounted_dir), "dev-entry": "/dev/disk99"}]}
            )
            return SimpleNamespace(returncode=0, stdout=payload, stderr=b"")
        return SimpleNamespace(returncode=0, stdout=b"", stderr=b"")

    monkeypatch.setattr(hfs_extract.subprocess, "run", _fake_run)
    receipt = hfs_extract.extract_to_path(
        img,
        out_mp3,
        target_name="AudionOut.mp3",
        candidate_suffix=".mp3",
        allow_hdiutil_fallback=True,
        hdiutil_timeout=15.0,
    )
    assert receipt["method"] == "hdiutil_readonly"
    assert receipt["bytes"] == 4
    assert receipt["sha256"] == hashlib.sha256(b"ID3!").hexdigest()
    assert out_mp3.read_bytes() == b"ID3!"
    assert len(receipt["mp3_candidates"]) == 2
    assert seen_calls[0][0][:4] == ["/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse"]
    assert seen_calls[0][1] == 15.0
    assert seen_calls[1][0] == ["/usr/bin/hdiutil", "detach", "/dev/disk99", "-force"]
    assert seen_calls[1][1] == 15.0
