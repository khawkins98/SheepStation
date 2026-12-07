import subprocess
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_siliconsheep_exchange_disk as exchange
from native_image_fixture import mounted_image, run_group


def test_successful_removable_eject_requires_absent_media_and_success():
    assert exchange.successful_removable_eject(
        "[ATA] removable=1 media=0 eject=1 eject_attempt=1"
    )
    assert not exchange.successful_removable_eject(
        "[ATA] removable=1 media=1 eject=0 eject_attempt=1"
    )
    assert not exchange.successful_removable_eject(
        "[ATA] removable=1 media=0 eject=0 eject_attempt=1"
    )
    assert not exchange.successful_removable_eject(
        "[ATA] removable=0 media=0 eject=1 eject_attempt=1"
    )


def test_hfs_root_names_and_read_file_use_native_hfsplus_for_hfsplus_images(monkeypatch, tmp_path):
    disk = tmp_path / "exchange.dsk"
    disk.write_bytes(b"hfsplus-image")
    state_dir = tmp_path / "hfs-state"
    calls = []

    monkeypatch.setattr(exchange.media, "inspect", lambda _p: SimpleNamespace(kind="apm-hfsplus-ata"))
    monkeypatch.setattr(exchange.shutil, "which", lambda _name: None)

    def fake_run(argv, **_kwargs):
        calls.append(argv)
        cmd = argv[2]
        state_file = Path(argv[argv.index("--state") + 1])
        vol = state_file.parent / "volume"
        if cmd == "attach":
            state_file.write_text('{"phase":"mounted"}')
            vol.mkdir(parents=True, exist_ok=True)
            (vol / ".fseventsd").mkdir(exist_ok=True)
            (vol / "host525.txt").write_bytes(b"hello hfs+")
            return subprocess.CompletedProcess(argv, 0, "", "")
        if cmd == "detach":
            state_file.unlink(missing_ok=True)
            return subprocess.CompletedProcess(argv, 0, "", "")
        raise AssertionError(f"unexpected command: {argv}")

    monkeypatch.setattr(exchange.subprocess, "run", fake_run)

    names = exchange.hfs_root_names(disk, state_dir)
    assert names == {"host525.txt"}
    assert not state_dir.exists()
    assert calls[0][1:4] == [str(exchange.NATIVE_HFSPLUS), "attach", "--image"]
    assert calls[1][1:4] == [str(exchange.NATIVE_HFSPLUS), "detach", "--state"]

    calls.clear()
    data = exchange.hfs_read_file(disk, "host525.txt", state_dir)
    assert data == b"hello hfs+"
    assert not state_dir.exists()
    assert [c[2] for c in calls] == ["attach", "detach"]


def test_hfs_read_file_detaches_and_removes_state_dir_on_missing_file(monkeypatch, tmp_path):
    disk = tmp_path / "exchange.dsk"
    disk.write_bytes(b"hfsplus-image")
    state_dir = tmp_path / "hfs-state"
    calls = []

    monkeypatch.setattr(exchange.media, "inspect", lambda _p: SimpleNamespace(kind="apm-hfsplus-ata"))

    def fake_run(argv, **_kwargs):
        calls.append(argv[2])
        state_file = Path(argv[argv.index("--state") + 1])
        if argv[2] == "attach":
            state_file.write_text('{"phase":"mounted"}')
            (state_file.parent / "volume").mkdir(parents=True, exist_ok=True)
            return subprocess.CompletedProcess(argv, 0, "", "")
        if argv[2] == "detach":
            state_file.unlink(missing_ok=True)
            return subprocess.CompletedProcess(argv, 0, "", "")
        raise AssertionError(argv)

    monkeypatch.setattr(exchange.subprocess, "run", fake_run)

    with pytest.raises(exchange.siliconsheep.AcceptanceError, match="not a regular file"):
        exchange.hfs_read_file(disk, "missing.txt", state_dir)
    assert calls == ["attach", "detach"]
    assert not state_dir.exists()


def test_native_hfsplus_mount_preserves_state_when_detach_fails(monkeypatch, tmp_path):
    disk = tmp_path / "exchange.dsk"
    disk.write_bytes(b"hfsplus-image")
    state_dir = tmp_path / "hfs-state"

    monkeypatch.setattr(exchange.media, "inspect", lambda _p: SimpleNamespace(kind="apm-hfsplus-ata"))

    def fake_run(argv, **_kwargs):
        state_file = Path(argv[argv.index("--state") + 1])
        if argv[2] == "attach":
            state_file.write_text('{"phase":"mounted"}')
            (state_file.parent / "volume").mkdir(parents=True, exist_ok=True)
            return subprocess.CompletedProcess(argv, 0, "", "")
        return subprocess.CompletedProcess(argv, 1, "", "Resource busy")

    monkeypatch.setattr(exchange.subprocess, "run", fake_run)

    with pytest.raises(exchange.siliconsheep.AcceptanceError, match="could not detach"):
        exchange.hfs_root_names(disk, state_dir)
    assert (state_dir / "mount.json").is_file()


def test_hfs_root_names_keeps_hfsutils_for_legacy_classic_hfs_import(monkeypatch, tmp_path):
    disk = tmp_path / "imported.dsk"
    disk.write_bytes(b"classic-hfs")
    state_dir = tmp_path / "hfs-state"
    seen = []

    monkeypatch.setattr(exchange.media, "inspect", lambda _p: SimpleNamespace(kind="apm-ata"))
    monkeypatch.setattr(exchange.shutil, "which", lambda name: f"/usr/bin/{name}")

    def fake_run(argv, **_kwargs):
        seen.append(Path(argv[0]).name)
        if Path(argv[0]).name == "hls":
            return subprocess.CompletedProcess(argv, 0, "host525.txt\nDesktop DB\n", "")
        return subprocess.CompletedProcess(argv, 0, "", "")

    monkeypatch.setattr(exchange.subprocess, "run", fake_run)

    assert exchange.hfs_root_names(disk, state_dir) == {"host525.txt", "Desktop DB"}
    assert seen == ["hmount", "hls", "humount"]
    assert not state_dir.exists()


@pytest.mark.skipif(sys.platform != "darwin", reason="native HFS+ roundtrip requires macOS hdiutil")
@pytest.mark.host_integration
def test_hfs_root_names_and_read_file_roundtrip_real_hfsplus_ata_without_hfsutils(monkeypatch, tmp_path):
    import apm
    import ata_driver

    spud = tmp_path / "spud.dsk"
    wrapped = tmp_path / "exchange.dsk"
    run_group(
        [sys.executable, str(exchange.NATIVE_HFSPLUS), "create",
         "--image", str(spud), "--size", str(4 * 1024 * 1024), "--name", "Test Exchange"],
        timeout=60,
    ).check_returncode()
    spud_info = exchange.media.inspect(spud)
    hfs_bytes = spud.read_bytes()[spud_info.hfs_start * 512:(spud_info.hfs_start + spud_info.hfs_blocks) * 512]
    prefix = apm.synthetic_apm_prefix(
        spud_info.hfs_blocks, ata_driver.driver_image(), writable=True,
        name="Test Exchange", exact_ddm_count=True,
    )
    wrapped.write_bytes(prefix + hfs_bytes + (b"\0" * (16 * 512)))

    seed_state = tmp_path / "seed" / "mount.json"
    with mounted_image(wrapped, seed_state) as volume:
        (volume / exchange.SOURCE_NAME).write_bytes(b"real hfs+ bytes\r")

    # Strip PATH so hfsutils cannot participate; HFS+ inspection must work natively.
    monkeypatch.setenv("PATH", "")
    state_dir = tmp_path / "inspect-state"
    assert exchange.SOURCE_NAME in exchange.hfs_root_names(wrapped, state_dir)
    assert not state_dir.exists()
    assert exchange.hfs_read_file(wrapped, exchange.SOURCE_NAME, state_dir) == b"real hfs+ bytes\r"
    assert not state_dir.exists()
