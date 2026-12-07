"""Offline contract tests for #1009 Gate A (`run_newworld_922_coexistence.py`)."""
from __future__ import annotations

import pytest

import run_newworld_922_coexistence as gate_a
from run_newworld_922_coexistence import QueueEntry


def test_derive_extfs_prefs_replaces_extfs_false_once(tmp_path):
    tpl = tmp_path / "base.prefs"
    tpl.write_text("cdrom false\nextfs false\nnogui true\n", encoding="utf-8")
    shared = tmp_path / "shared"
    shared.mkdir()
    out = tmp_path / "derived.prefs"

    info = gate_a.derive_extfs_prefs(tpl, shared, out)
    rendered = out.read_text(encoding="utf-8")
    assert f"extfs {shared}\n" in rendered
    assert "extfs false" not in rendered
    assert info["replaced"] == f"extfs false -> extfs {shared}"


def test_derive_extfs_prefs_refuses_template_without_extfs_false(tmp_path):
    tpl = tmp_path / "bad.prefs"
    tpl.write_text("extfs /already\n", encoding="utf-8")
    with pytest.raises(ValueError, match="extfs false"):
        gate_a.derive_extfs_prefs(tpl, tmp_path / "s", tmp_path / "out.prefs")


def test_parse_option1a_identity_extracts_fields():
    log = "\n".join([
        "rom=v02.28 osVersion=0x0922",
        "[EXTFS-UNIT62] decision=SKIPPED-UNIT62-ALREADY-LIVE UTableBase=0x006c2750 UnitNtryCnt=96 UT[62]=0x00041cb4",
        "[DISK-CLASSIC] refnum: unit 94 is free -> refnum -95 (UTableBase=0x006c2750 UnitNtryCnt=96, unit 62 reserved)",
        "[DISK-CLASSIC] MOUNTED drive=2 refnum=-95 name='WorkDisk1'",
    ])
    parsed = gate_a.parse_option1a_identity(log)
    assert parsed == {
        "unit62Decision": "SKIPPED-UNIT62-ALREADY-LIVE",
        "unit62Handle": "0x00041cb4",
        "diskUnit": 94,
        "diskRefNum": -95,
        "initialMount": {"drive": 2, "refnum": -95, "name": "WorkDisk1"},
        "rom": "v02.28",
        "osVersion": "0x0922",
    }


def test_parse_dump_queues_filters_by_exact_tag():
    log = "\n".join([
        "[DISK-CLASSIC] other dqe#0 drive=8 refnum=-54 inPlace=8 blocks=4193071",
        "[DISK-CLASSIC] coexist5 dqe#0 drive=8 refnum=-54 inPlace=8 blocks=4193071",
        "[DISK-CLASSIC] coexist5 dqe#1 drive=1 refnum=-63 inPlace=8 blocks=65535",
        "[DISK-CLASSIC] coexist5 vcb#0 drive=8 refnum=-54 sig=0x482b name='untitled'",
        "[DISK-CLASSIC] coexist5 vcb#1 drive=1 refnum=-63 sig=0x4244 name='Unix'",
    ])
    dqes, vcbs = gate_a.parse_dump_queues(log, "coexist5")
    assert len(dqes) == 2 and dqes[0].drive == 8 and dqes[1].refnum == -63
    assert len(vcbs) == 2 and vcbs[0].name == "untitled" and vcbs[1].name == "Unix"


def _five_vol_sample(*, w1_ref: int = -95, w1_inplace: int = 8, include_cd: bool = True):
    dqes = [
        QueueEntry(drive=8, refnum=-54, in_place=8, blocks=4193071),
        QueueEntry(drive=1, refnum=-63, in_place=8, blocks=65535),
        QueueEntry(drive=2, refnum=w1_ref, in_place=w1_inplace, blocks=65536),
        QueueEntry(drive=3, refnum=-95, in_place=8, blocks=65536),
    ]
    vcbs = [
        QueueEntry(drive=8, refnum=-54, sig="0x482b", name="untitled"),
        QueueEntry(drive=1, refnum=-63, sig="0x4244", name="Unix"),
        QueueEntry(drive=2, refnum=w1_ref, sig="0x482b", name="WorkDisk1"),
        QueueEntry(drive=3, refnum=-95, sig="0x482b", name="LibDisk2"),
    ]
    if include_cd:
        dqes.append(QueueEntry(drive=4, refnum=-63, in_place=8, blocks=1184661))
        vcbs.append(QueueEntry(drive=4, refnum=-63, sig="0x4244", name="Mac OS 9.2.2"))
    return vcbs, dqes


def test_verify_five_volume_coexistence_accepts_clean_layout():
    vcbs, dqes = _five_vol_sample()
    res = gate_a.verify_five_volume_coexistence(
        vcbs, dqes, work1_drive=2, work2_drive=3, work1_name="WorkDisk1", work2_name="LibDisk2",
    )
    assert res["startup"]["drive"] == 8
    assert res["extfs"] == {"drive": 1, "refnum": -63, "name": "Unix"}
    assert res["work1"] == {"drive": 2, "refnum": -95, "name": "WorkDisk1"}
    assert res["work2"] == {"drive": 3, "refnum": -95, "name": "LibDisk2"}
    assert res["cd"] == {"drive": 4, "refnum": -63, "name": "Mac OS 9.2.2"}


@pytest.mark.parametrize(
    "kwargs,match",
    [
        ({"w1_ref": -63}, "Option 1A violated"),
        ({"w1_inplace": 1}, "fixed .Disk violated"),
        ({"include_cd": False}, "Expected 1 ATAPI CD volume"),
    ],
)
def test_verify_five_volume_coexistence_rejects_violations(kwargs, match):
    vcbs, dqes = _five_vol_sample(**kwargs)
    with pytest.raises(AssertionError, match=match):
        gate_a.verify_five_volume_coexistence(
            vcbs, dqes, work1_drive=2, work2_drive=3, work1_name="WorkDisk1", work2_name="LibDisk2",
        )
