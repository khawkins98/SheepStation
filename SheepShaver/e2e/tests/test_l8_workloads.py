"""Offline tests for the L8 modern & preservation guest workload corpus."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys

import pytest

import l8_workloads

E2E_DIR = Path(__file__).resolve().parents[1]
EXPECTED_IDS = {
    "os9-enforcer",
    "classic-media-center",
    "h264-classic",
    "idea-on",
    "macsurf",
    "aura",
}


def test_corpus_registers_all_six_external_targets():
    assert set(l8_workloads.L8_WORKLOADS) == EXPECTED_IDS
    assert len(l8_workloads.L8_CORPUS) == 6
    for item in l8_workloads.L8_CORPUS:
        assert item.external_only is True
        assert item.source_imported is False
        assert item.kind in ("external-guest-binary", "external-preservation-media")


def test_corpus_separates_macsurf_plain_relay_from_unmeasured_without_media():
    summary = l8_workloads.partition_corpus_status()
    assert summary["verified_tls_plain_relay"] == ["macsurf"]
    assert set(summary["unmeasured_without_local_media"]) == EXPECTED_IDS


def test_os9_enforcer_requires_exact_v0228_256mib_and_vm_guest_controlled(tmp_path):
    media = tmp_path / "os9-enforcer.dsk"
    media.write_bytes(b"placeholder")
    wl = l8_workloads.L8_WORKLOADS["os9-enforcer"]

    wrong_rom = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.27", ram_mib=256, vm_off="0", media_path=media
    )
    assert wrong_rom.verdict == "INCOMPATIBLE"
    assert any("v02.28" in r for r in wrong_rom.reasons)

    low_ram = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=128, vm_off="0", media_path=media
    )
    assert low_ram.verdict == "INCOMPATIBLE"
    assert any("256" in r for r in low_ram.reasons)

    hybrid_vm_off = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="1", media_path=media
    )
    assert hybrid_vm_off.verdict == "INCOMPATIBLE"
    assert any("NS_M18_GUEST_VM_OFF=0" in r for r in hybrid_vm_off.reasons)

    ready = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="0", media_path=media
    )
    assert ready.verdict == "READY"


def test_macsurf_ram_requirement_vs_size_resource(tmp_path):
    media = tmp_path / "macsurf-1.3.1.dsk"
    media.write_bytes(b"placeholder")
    wl = l8_workloads.L8_WORKLOADS["macsurf"]
    assert wl.guest_size_mib == (164, 194)
    assert wl.tls_plain_relay_verified is True

    for too_small in (64, 128):
        res = l8_workloads.validate_profile_compatibility(
            wl, rom="v02.28", ram_mib=too_small, vm_off="0", media_path=media
        )
        assert res.verdict == "INCOMPATIBLE"
        assert any("164/194" in r and "256" in r for r in res.reasons)

    for valid_ram in (256, 512):
        res = l8_workloads.validate_profile_compatibility(
            wl, rom="v02.28", ram_mib=valid_ram, vm_off="0", media_path=media
        )
        assert res.verdict == "READY"


def test_idea_on_missing_bincue_cdda_caveat(tmp_path):
    wl = l8_workloads.L8_WORKLOADS["idea-on"]
    cue_file = tmp_path / "IDEA_ON.cue"
    cue_file.write_text("FILE \"IDEA_ON.bin\" BINARY\n", encoding="utf-8")

    cue_res = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="0", media_path=cue_file
    )
    assert cue_res.verdict == "INCOMPATIBLE"
    assert any("BINCUE" in r or "BIN/CUE" in r for r in cue_res.reasons)

    iso_file = tmp_path / "IDEA_ON.iso"
    iso_file.write_bytes(b"iso")
    iso_res = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="0", media_path=iso_file
    )
    assert iso_res.verdict == "READY"
    assert any("BINCUE" in c and "CD-DA" in c for c in iso_res.caveats)


@pytest.mark.parametrize("workload_id", sorted(EXPECTED_IDS))
def test_missing_or_absent_external_media_fails_closed_unmeasured(tmp_path, monkeypatch, workload_id):
    wl = l8_workloads.L8_WORKLOADS[workload_id]
    if wl.env_envvar:
        monkeypatch.delenv(wl.env_envvar, raising=False)

    none_res = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="0", media_path=None
    )
    assert none_res.verdict == "UNMEASURED"

    absent_res = l8_workloads.validate_profile_compatibility(
        wl, rom="v02.28", ram_mib=256, vm_off="0", media_path=tmp_path / "does-not-exist.dsk"
    )
    assert absent_res.verdict == "UNMEASURED"


def test_cli_reports_unmeasured_exit_3_and_validates_real_profile():
    proc = subprocess.run(
        [
            sys.executable,
            str(E2E_DIR / "l8_workloads.py"),
            "--check",
            "--workload",
            "os9-enforcer",
            "--resolve-profile",
            "--json",
        ],
        cwd=E2E_DIR,
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc.returncode == 3
    payload = json.loads(proc.stdout)
    assert payload["workload_id"] == "os9-enforcer"
    assert payload["verdict"] == "UNMEASURED"
    assert payload["profile"] == "newworld-native-product-v0228"
