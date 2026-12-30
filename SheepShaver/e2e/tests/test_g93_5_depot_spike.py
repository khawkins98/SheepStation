"""Offline unit tests for Spike 3 (G93-5) immutable depot fixture & queue verification."""
from __future__ import annotations

import shutil
from pathlib import Path

import pytest

import run_g93_5_depot_spike as spike3


def test_build_and_verify_depot_image(tmp_path: Path) -> None:
    if not all(shutil.which(t) for t in ("hformat", "hcopy", "hattrib", "hls", "humount")):
        pytest.skip("hfsutils not installed")

    app_data = b"Joy!peffpwpc" + b"\x00" * 64
    app_rsrc = spike3.build_minimal_resource_fork([(b"cfrg", 0, b"\x00" * 32)])
    app_mb = spike3.build_macbinary_two_fork(
        "MockDepotApp",
        ftype=b"APPL",
        creator=b"TST1",
        data_fork=app_data,
        rsrc_fork=app_rsrc,
    )
    app_bin = tmp_path / "MockDepotApp.bin"
    app_bin.write_bytes(app_mb)

    out_dir = tmp_path / "out"
    info = spike3.build_depot_image(out_dir, app_bin)
    depot_path = Path(info["path"])

    assert depot_path.is_file()
    assert depot_path.name == f"Sheep Depot-{info['sha256']}.dsk"
    assert info["bytes"] == spike3.DEPOT_TOTAL_BYTES
    assert info["app_name"] == "MockDepotApp"
    assert info["app_data_len"] == len(app_data)
    assert info["app_rsrc_len"] == len(app_rsrc)
    assert info["data_file_len"] == len(spike3.DEPOT_DATA_PAYLOAD)
    assert info["twofork_data_len"] == len(spike3.DEPOT_FORK_DATA)


def test_verify_coexistence_queues_extfs_on_and_off() -> None:
    log_on = "\n".join([
        "[DISK-CLASSIC] test1 dqe#0 drive=8 refnum=-54 inPlace=8 blocks=4194304",
        "[DISK-CLASSIC] test1 dqe#1 drive=1 refnum=-63 inPlace=8 blocks=0",
        "[DISK-CLASSIC] test1 dqe#2 drive=9 refnum=-95 inPlace=8 blocks=65536",
        "[DISK-CLASSIC] test1 dqe#3 drive=10 refnum=-95 inPlace=8 blocks=32768",
        "[DISK-CLASSIC] test1 dqe#4 drive=4 refnum=-53 inPlace=1 blocks=1400000",
        "[DISK-CLASSIC] test1 vcb#0 drive=8 refnum=-54 sig=0x482b name='untitled'",
        "[DISK-CLASSIC] test1 vcb#1 drive=1 refnum=-63 sig=0x4244 name='Unix'",
        "[DISK-CLASSIC] test1 vcb#2 drive=9 refnum=-95 sig=0x482b name='WorkDisk'",
        "[DISK-CLASSIC] test1 vcb#3 drive=10 refnum=-95 sig=0x4244 name='Sheep Depot'",
        "[DISK-CLASSIC] test1 vcb#4 drive=4 refnum=-53 sig=0x482b name='Mac OS 9.2.2'",
    ])
    dqes, vcbs = spike3.parse_dump_queues(log_on, "test1")
    summary = spike3.verify_coexistence_queues(
        vcbs,
        dqes,
        work_drive=9,
        work_name="WorkDisk",
        depot_drive=10,
        expect_extfs=True,
    )
    assert summary["ata_master"]["name"] == "untitled"
    assert summary["atapi_slave"]["name"] == "Mac OS 9.2.2"
    assert summary["work"]["drive"] == 9
    assert summary["depot"]["drive"] == 10
    assert summary["extfs"]["drive"] == 1

    # Negative control: missing ExtFS when expect_extfs=True fails.
    vcbs_no_ext = [v for v in vcbs if v.drive != 1]
    with pytest.raises(AssertionError, match="ExtFS"):
        spike3.verify_coexistence_queues(
            vcbs_no_ext,
            dqes,
            work_drive=9,
            work_name="WorkDisk",
            depot_drive=10,
            expect_extfs=True,
        )
    # ExtFS OFF succeeds when ExtFS is absent.
    summary_off = spike3.verify_coexistence_queues(
        vcbs_no_ext,
        [d for d in dqes if d.drive != 1],
        work_drive=9,
        work_name="WorkDisk",
        depot_drive=10,
        expect_extfs=False,
    )
    assert summary_off["extfs"] is None
