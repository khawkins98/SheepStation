"""Offline harness contract checks for Stage 2 Unified CD acceptance scenarios."""
import hashlib
import json
from pathlib import Path

import pytest

import run_unified_cd_stage2 as stage2
from sse2e import session


CLEAN_LOG = "\n".join([
    "[ARCHITECTURE] architecture=coherent rom=v02.28",
    "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    session.CUDA_UNWIND_MARKER,
    "[UI-AUTH] AF0-LIVE t_ms=30 phase=0 from=ffff to=0000",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    session.POWERDOWN_ACK_MARKER,
])


def test_verify_unified_bundle_checks_pins_and_volume_name(tmp_path):
    img = tmp_path / "SheepStation.img"
    img.write_bytes(b"synthetic")
    img_sha = hashlib.sha256(b"synthetic").hexdigest()
    catalog = tmp_path / "upgrade-disc.json"
    catalog.write_text(json.dumps({"media": {"image_sha256": img_sha}}))
    cat_sha = hashlib.sha256(catalog.read_bytes()).hexdigest()
    (tmp_path / "upgrade-disc-pin.json").write_text(json.dumps({
        "image_filename": img.name,
        "image_sha256": img_sha,
        "catalog_sha256": cat_sha,
    }))
    (tmp_path / "manifest.json").write_text(json.dumps({
        "volume_name": "SheepStation",
        "disc_version": 18,
    }))

    info = stage2.verify_unified_bundle(tmp_path)
    assert info["disc_version"] == 18

    (tmp_path / "manifest.json").write_text(json.dumps({"volume_name": "SheepStation Guest Tools"}))
    with pytest.raises(stage2.Stage2ContractError, match="SheepStation"):
        stage2.verify_unified_bundle(tmp_path)


def test_scenario1_enhanced_two_disc_requires_single_restart_and_no_second_boot_staging():
    receipt = {"install_record": {"creator": "SSOS"}}
    res = stage2.verify_scenario1_evidence(
        boot_log_text=CLEAN_LOG,
        final_profile={"os93_setup": None, "stage_guest_tools_on_next_boot": False},
        receipt_verify_result=receipt,
        ro_disk_refusal_observed=True,
    )
    assert res["resets"] == 1
    assert res["dserr"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="stage_guest_tools_on_next_boot|second-boot"):
        stage2.verify_scenario1_evidence(
            boot_log_text=CLEAN_LOG,
            final_profile={"os93_setup": None, "stage_guest_tools_on_next_boot": True},
            receipt_verify_result=receipt,
            ro_disk_refusal_observed=True,
        )


def test_scenario2_faithful_atapi_retention_across_update():
    single_boot = CLEAN_LOG.replace(session.CUDA_UNWIND_MARKER + "\n", "")
    res = stage2.verify_scenario2_evidence(
        boot_log_text=single_boot,
        first_insert_event={"route": "atapi", "stamp": {"disc_version": 17}},
        second_insert_event={"route": "atapi", "stamp": {"disc_version": 18}},
        updated_profile={
            "machine_capability": "faithful",
            "runtime_optical_media": "/tmp/guest-tools/sheepstation-guest-tools-1234.img",
        },
    )
    assert res["disc_version_after"] == 18

    with pytest.raises(stage2.Stage2ContractError, match="ATAPI"):
        stage2.verify_scenario2_evidence(
            boot_log_text=single_boot,
            first_insert_event={"route": "atapi", "stamp": {"disc_version": 17}},
            second_insert_event={"route": "transient-disk", "stamp": {"disc_version": 18}},
            updated_profile={"machine_capability": "faithful", "runtime_optical_media": "/tmp/x.img"},
        )


def test_scenario3_occupied_atapi_disk_fallback_fingerprints_and_suspend_refusal():
    running_log = CLEAN_LOG.replace("\n" + session.POWERDOWN_ACK_MARKER, "")
    res = stage2.verify_scenario3_evidence(
        boot_log_text=running_log,
        insert_event={"route": "transient-disk", "disc": "/tmp/sheepstation-disc.img"},
        pre_attach_listing=[{"path": "/tmp/work.dsk", "installed": True, "mount_state": "mounted"}],
        live_fingerprints={
            "timezone": "America/New_York",
            "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
            "sheepssl_guide_url": "http://10.0.2.2:4430/",
        },
        suspend_while_attached_error="Detach SheepStation Disc before saving a snapshot or suspending (hle_disk_0 .Disk read-only).",
        detach_event={"event": "sheepstationDiscDetached", "disc": "/tmp/sheepstation-disc.img"},
        post_detach_resume_boot_log=CLEAN_LOG,
    )
    assert res["resume_boot"]["shutdown"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="Spike 3"):
        stage2.verify_scenario3_evidence(
            boot_log_text=running_log,
            insert_event={"route": "transient-disk", "disc": "/tmp/sheepstation-disc.img"},
            pre_attach_listing=[{"path": "/tmp/work.dsk", "installed": True, "mount_state": "not-mounted"}],
            live_fingerprints={
                "timezone": "UTC",
                "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
                "sheepssl_guide_url": "http://10.0.2.2:4430/",
            },
            suspend_while_attached_error="Detach SheepStation Disc",
            detach_event={"disc": "/tmp/sheepstation-disc.img"},
            post_detach_resume_boot_log=CLEAN_LOG,
        )


def test_scenario4_locked_cd_boot_guard():
    res = stage2.verify_scenario4_evidence(
        boot_log_text=CLEAN_LOG,
        guard_report={"boot_volume_is_writable": False, "refused_cleanly": True},
    )
    assert res["dserr"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="gt_boot_volume_is_writable"):
        stage2.verify_scenario4_evidence(
            boot_log_text=CLEAN_LOG,
            guard_report={"boot_volume_is_writable": True, "refused_cleanly": True},
        )


def test_stage2_env_strips_ambient_ns_vars_and_requires_product_profile(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_M18_DISK_CLASSIC_IMAGE", "/ambient.img")
    env = stage2.build_stage2_profile_env(tmp_path / "VMs", tmp_path / "SheepShaver", tmp_path / "disc")
    assert "NS_M18_DISK_CLASSIC_IMAGE" not in env
    assert env["NS_GUEST_TOOLS_BUNDLE"] == env["NS_UPGRADE_DISC_BUNDLE"]

    args = stage2.parse_args([
        "--scenario", "scenario1-enhanced-two-disc",
        "--package-binary", "/bin/true",
        "--emulator", "/bin/true",
        "--iso", "/a.iso",
        "--disc", "/disc",
        "--out", "/out",
    ])
    assert args.profile == "newworld-native-product-v0228"
