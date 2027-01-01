#!/usr/bin/env python3
"""Stage 2 Unified SheepStation CD acceptance witnesses (Scenarios 1-4).

Offline unit tests in tests/test_unified_cd_stage2.py exercise the verifier
contracts only; live Mac OS 9.2.2 acceptance runs require a built unified
`sheepstation-disc` bundle, `newworld-native-product-v0228`, and `ns-host-lease`.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

import run_os93_guest_install as engine
import run_os93_setup as os93_setup
import run_siliconsheep_install as apple
from sse2e import fast_path, rpc, session, siliconsheep

UNIFIED_VOLUME_NAME = "SheepStation"
REQUIRED_ROM = "v02.28"
REQUIRED_OS_VERSION = "0x0922"
SUPPORTED_PROFILE = "newworld-native-product-v0228"
STAGE2_SCENARIOS = (
    "scenario1-enhanced-two-disc",
    "scenario2-faithful-atapi-control",
    "scenario3-occupied-atapi-disk-fallback",
    "scenario4-locked-cd-boot-guard",
)
READ_ONLY_DISK_REFUSALS = ("read-only", ".Disk", "Detach SheepStation Disc")


class Stage2ContractError(RuntimeError):
    """Raised when a Stage 2 witness check fails."""


def require(ok: bool, message: str) -> None:
    if not ok:
        raise Stage2ContractError(message)


def sha256_file(path: Path) -> str:
    with path.open("rb") as fh:
        return hashlib.file_digest(fh, "sha256").hexdigest()


def verify_unified_bundle(disc_dir: Path) -> dict:
    """Validate that `disc_dir` holds a coherent unified `SheepStation` CD bundle."""
    disc_dir = Path(disc_dir).resolve(strict=True)
    pin_path = disc_dir / "upgrade-disc-pin.json"
    catalog_path = disc_dir / "upgrade-disc.json"
    gt_manifest_path = disc_dir / "manifest.json"
    for p in (pin_path, catalog_path, gt_manifest_path):
        require(p.is_file(), f"missing unified bundle file: {p.name}")

    pin = json.loads(pin_path.read_text(encoding="utf-8"))
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    gt_manifest = json.loads(gt_manifest_path.read_text(encoding="utf-8"))

    image = os93_setup.contained(disc_dir / pin["image_filename"], disc_dir)
    require(sha256_file(image) == pin["image_sha256"], "unified image sha256 mismatch")
    require(sha256_file(catalog_path) == pin["catalog_sha256"], "unified catalog sha256 mismatch")
    require(
        catalog.get("media", {}).get("image_sha256") == pin["image_sha256"],
        "catalog media digest disagrees with pin",
    )
    volume_name = gt_manifest.get("volume_name") or gt_manifest.get("volumeName")
    if volume_name is not None:
        require(
            volume_name == UNIFIED_VOLUME_NAME,
            f"expected unified volume name {UNIFIED_VOLUME_NAME!r}, got {volume_name!r}",
        )
    return {
        "bundle_dir": str(disc_dir),
        "image": str(image),
        "image_sha256": pin["image_sha256"],
        "disc_version": gt_manifest.get("disc_version") or gt_manifest.get("discVersion"),
    }


def verify_clean_922_boot_log(boot_log_text: str, *, require_shutdown: bool = True) -> dict:
    """Confirm authentic Mac OS 9.2.2 (v02.28) boot, clean DSErrCode, and clean shutdown."""
    require(f"rom={REQUIRED_ROM}" in boot_log_text, f"missing rom={REQUIRED_ROM} in boot log")
    require(
        f"osVersion={REQUIRED_OS_VERSION}" in boot_log_text,
        f"missing osVersion={REQUIRED_OS_VERSION} in boot log",
    )
    require("[READY] desktop settled" in boot_log_text, "missing [READY] desktop settled")

    dserr_codes = re.findall(r"\[UI-AUTH\]\s+AF0-LIVE\b[^\n]*\bto=([0-9a-fA-F]+)", boot_log_text)
    require(bool(dserr_codes), "missing [UI-AUTH] AF0-LIVE witness in boot log")
    bad_dserr = [code for code in dserr_codes if code.lower() not in ("0000", "ffff")]
    require(not bad_dserr, f"non-zero DSErrCode transitions observed: {bad_dserr}")

    if require_shutdown:
        has_shutdown = (
            session.POWERDOWN_ACK_MARKER in boot_log_text
            or session.PMU_POWERDOWN_ACK_MARKER in boot_log_text
        )
        require(has_shutdown, "missing clean guest shutdown acknowledgement")

    return {
        "rom": REQUIRED_ROM,
        "osVersion": REQUIRED_OS_VERSION,
        "dserr": "clean",
        "shutdown": "clean" if require_shutdown else "running",
    }


def verify_scenario1_evidence(
    *,
    boot_log_text: str,
    final_profile: dict,
    receipt_verify_result: dict,
    ro_disk_refusal_observed: bool,
) -> dict:
    """Scenario 1: Enhanced two-disc OS 9.3 install in one Restart + optional GT pre-install."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=True)
    resets = session.reset_ack_count(boot_log_text)
    require(resets == 1, f"expected exactly 1 guest Restart in two-disc setup, got {resets}")
    require(
        final_profile.get("os93_setup") is None,
        f"expected cleared os93_setup, got {final_profile.get('os93_setup')!r}",
    )
    require(
        not final_profile.get("stage_guest_tools_on_next_boot"),
        "Scenario 1 must not stage second-boot ATAPI insertion after unified install",
    )
    require(
        receipt_verify_result.get("install_record", {}).get("creator") == "SSOS",
        "expected frozen SSOS OS receipt",
    )
    require(ro_disk_refusal_observed, "missing read-only/transient companion snapshot refusal proof")
    return {"scenario": "scenario1-enhanced-two-disc", **boot, "resets": resets}


def verify_scenario2_evidence(
    *,
    boot_log_text: str,
    first_insert_event: dict,
    second_insert_event: dict,
    updated_profile: dict,
) -> dict:
    """Scenario 2: Faithful ATAPI control + `atapi0` retention across simulated app update."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=True)
    require(
        updated_profile.get("machine_capability", "faithful") == "faithful",
        "Scenario 2 requires faithful machine capability",
    )
    require(
        first_insert_event.get("route") == "atapi",
        f"expected ATAPI-first route when slot 1 is free, got {first_insert_event!r}",
    )
    require(
        second_insert_event.get("route") == "atapi",
        f"expected ATAPI retention across app update, got {second_insert_event!r}",
    )
    require(
        bool(updated_profile.get("runtime_optical_media")),
        "expected runtime_optical_media to reflect atapi0 retention",
    )
    v_before = first_insert_event.get("stamp", {}).get("disc_version")
    v_after = second_insert_event.get("stamp", {}).get("disc_version")
    require(
        v_before is not None and v_after is not None and v_after >= v_before,
        f"invalid simulated app update disc versions: {v_before!r} -> {v_after!r}",
    )
    return {
        "scenario": "scenario2-faithful-atapi-control",
        **boot,
        "disc_version_before": v_before,
        "disc_version_after": v_after,
    }


def verify_scenario3_evidence(
    *,
    boot_log_text: str,
    insert_event: dict,
    pre_attach_listing: list[dict],
    live_fingerprints: dict,
    suspend_while_attached_error: str,
    detach_event: dict,
    post_detach_resume_boot_log: str,
) -> dict:
    """Scenario 3: Occupied ATAPI + Work Disk `.Disk` fallback + fingerprints + Suspend gating."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=False)
    require(
        insert_event.get("route") == "transient-disk",
        f"expected transient-disk fallback when slot 1 is occupied, got {insert_event!r}",
    )
    work_entries = [e for e in pre_attach_listing if e.get("installed")]
    require(
        bool(work_entries) and all(e.get("mount_state") == "mounted" for e in work_entries),
        f"Spike 3 violation: Work Disk was not settled (mounted) before .Disk attach: {pre_attach_listing!r}",
    )
    require(bool(live_fingerprints.get("timezone")), "missing live timezone fingerprint")
    require(
        "NS_GS_FLAG_SHEEPSSL_EFFECTIVE" in live_fingerprints,
        "missing NS_GS_FLAG_SHEEPSSL_EFFECTIVE fingerprint",
    )
    require(
        live_fingerprints.get("sheepssl_guide_url") == "http://10.0.2.2:4430/",
        f"unexpected SheepSSL guide URL: {live_fingerprints.get('sheepssl_guide_url')!r}",
    )
    require(
        any(tok in suspend_while_attached_error for tok in READ_ONLY_DISK_REFUSALS),
        f"expected Suspend refusal mentioning transient/read-only .Disk or hle_disk_0, got: {suspend_while_attached_error!r}",
    )
    require(
        bool(detach_event.get("disc")),
        f"expected confirmed detach event, got {detach_event!r}",
    )
    resume_boot = verify_clean_922_boot_log(post_detach_resume_boot_log, require_shutdown=True)
    return {
        "scenario": "scenario3-occupied-atapi-disk-fallback",
        "initial_boot": boot,
        "resume_boot": resume_boot,
        "fingerprints": live_fingerprints,
    }


def verify_scenario4_evidence(
    *,
    boot_log_text: str,
    guard_report: dict,
) -> dict:
    """Scenario 4: Locked CD-boot guard `gt_boot_volume_is_writable()` prevents writes on read-only media."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=True)
    require(
        guard_report.get("boot_volume_is_writable") is False,
        f"expected gt_boot_volume_is_writable() == False, got {guard_report!r}",
    )
    require(
        guard_report.get("refused_cleanly") is True,
        f"expected clean refusal without guest crash, got {guard_report!r}",
    )
    return {"scenario": "scenario4-locked-cd-boot-guard", **boot}


def build_stage2_profile_env(library: Path, emulator: Path, disc: Path) -> dict[str, str]:
    """Isolated product environment matching Stage 2 contract (no ambient NS_* overrides)."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        TMPDIR=str(library.parent),
        NS_SLOT_BINARY=str(emulator),
        NS_UPGRADE_DISC_BUNDLE=str(disc),
        NS_GUEST_TOOLS_BUNDLE=str(disc),
        NS_SHEEPSSL_DIR=str(library.parent / "sheepssl"),
    )
    return env


def run_live(args: argparse.Namespace) -> None:
    """Live 9.2.2 Stage 2 execution entry point (requires built unified CD & Wave 3 lease)."""
    bundle_info = verify_unified_bundle(args.disc)
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "bundle.json").write_text(json.dumps(bundle_info, indent=2) + "\n", encoding="utf-8")

    if args.scenario == "scenario1-enhanced-two-disc":
        cmd = [
            sys.executable,
            str(Path(__file__).resolve().parent / "run_os93_setup.py"),
            "--package-binary", str(args.package_binary),
            "--emulator", str(args.emulator),
            "--iso", str(args.iso),
            "--disc", str(args.disc),
            "--out", str(args.out / "scenario1"),
        ]
        if args.existing:
            cmd.extend(["--existing", str(args.existing)])
        if args.gt_preinstall:
            cmd.append("--gt-preinstall")
        subprocess.run(cmd, check=True)
        return

    raise Stage2ContractError(
        f"Live runner for {args.scenario} uses Wave 3 guest binaries via --profile {SUPPORTED_PROFILE}; "
        "run run_os93_setup.py for Scenario 1 or invoke with built Wave 3 artifacts."
    )


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenario", choices=STAGE2_SCENARIOS, required=True)
    parser.add_argument("--package-binary", type=Path, required=True)
    parser.add_argument("--emulator", type=Path, required=True)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--disc", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--existing", type=Path)
    parser.add_argument("--gt-preinstall", action="store_true")
    parser.add_argument("--profile", default=SUPPORTED_PROFILE)
    return parser.parse_args(argv)


def main() -> None:
    args = parse_args()
    require(
        args.profile == SUPPORTED_PROFILE,
        f"Stage 2 witnesses require --profile {SUPPORTED_PROFILE}, got {args.profile!r}",
    )
    run_live(args)


if __name__ == "__main__":
    main()
