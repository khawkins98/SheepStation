#!/usr/bin/env python3
"""Offline manifest and compatibility preflight for the L8 external guest corpus.

All six L8 workloads are external guest binaries or preservation media only; zero
guest or external source code is imported into the host emulator. Missing external
media fails closed with UNMEASURED rather than fabricating readiness or falling
back to unrelated system images.
"""

from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from typing import Iterable, Mapping

E2E_DIR = Path(__file__).resolve().parent
SHEEPSHAVER_DIR = E2E_DIR.parent
TOOLS_DIR = SHEEPSHAVER_DIR / "tools"
SLOT_BOOT = TOOLS_DIR / "ss-slot-boot.sh"

DEFAULT_PROFILE = "newworld-native-product-v0228"
SUPPORTED_ROM_ASSET = "rom-newworld-922"
UNSUPPORTED_BINCUE_SUFFIXES = (".cue", ".bin")


@dataclass(frozen=True)
class L8Workload:
    """Declarative specification of one external L8 guest workload."""

    id: str
    title: str
    upstream_ref: str
    kind: str
    external_only: bool = True
    source_imported: bool = False
    default_profile: str = DEFAULT_PROFILE
    required_rom: str = "v02.28"
    min_ram_mib: int = 256
    recommended_ram_mib: int = 256
    guest_size_mib: tuple[int, ...] = ()
    requires_vm_guest_controlled: bool = False
    requires_bincue_cdda: bool = False
    requires_audio: bool = False
    tls_plain_relay_verified: bool = False
    env_envvar: str = ""
    caveats: tuple[str, ...] = ()


L8_CORPUS: tuple[L8Workload, ...] = (
    L8Workload(
        id="os9-enforcer",
        title="OS9 Enforcer",
        upstream_ref="matjam/os9-enforcer",
        kind="external-guest-binary",
        min_ram_mib=256,
        recommended_ram_mib=256,
        requires_vm_guest_controlled=True,
        env_envvar="NS_E2E_L8_OS9_ENFORCER_MEDIA",
        caveats=(
            "Requires exact v02.28 ROM, Coherent Memory, 256 MiB RAM, and guest-controlled VM "
            "(NS_M18_GUEST_VM_OFF=0 or unset inside #3451 scope; refuses NS_M18_GUEST_VM_OFF=1).",
        ),
    ),
    L8Workload(
        id="classic-media-center",
        title="Classic Media Center",
        upstream_ref="smithwicks-red/classic-media-center",
        kind="external-guest-binary",
        min_ram_mib=256,
        recommended_ram_mib=256,
        requires_audio=True,
        env_envvar="NS_E2E_L8_CLASSIC_MEDIA_CENTER_MEDIA",
        caveats=(
            "External PowerPC Mac OS 9 media player binary; requires audio enabled and supplied media.",
        ),
    ),
    L8Workload(
        id="h264-classic",
        title="H.264 Classic",
        upstream_ref="smithwicks-red/h264-classic",
        kind="external-guest-binary",
        min_ram_mib=256,
        recommended_ram_mib=256,
        requires_audio=True,
        env_envvar="NS_E2E_L8_H264_CLASSIC_MEDIA",
        caveats=(
            "External CPU-bound H.264 decoder binary; requires 256 MiB+ RAM and test clip media.",
        ),
    ),
    L8Workload(
        id="idea-on",
        title="IDEA_ON>!",
        upstream_ref="Troy Innocent (IDEA_ON>!)",
        kind="external-preservation-media",
        min_ram_mib=256,
        recommended_ram_mib=256,
        requires_bincue_cdda=True,
        requires_audio=True,
        env_envvar="NS_E2E_L8_IDEA_ON_MEDIA",
        caveats=(
            "Missing BINCUE CD-DA caveat: SheepStation has no BIN/CUE parser (--with-bincue was "
            "retired with BasiliskII); native ATAPI mounts 2048-byte ISOs only, leaving Red Book "
            "CD-DA audio tracks unmeasured/unsupported.",
        ),
    ),
    L8Workload(
        id="macsurf",
        title="MacSurf v1.3.1",
        upstream_ref="ptrickyy/macsurf",
        kind="external-guest-binary",
        min_ram_mib=256,
        recommended_ram_mib=512,
        guest_size_mib=(164, 194),
        tls_plain_relay_verified=True,
        env_envvar="NS_E2E_L8_MACSURF_MEDIA",
        caveats=(
            "MacSurf v1.3.1 declares a 164/194 MB SIZE memory partition, requiring 256 MiB or "
            "512 MiB guest RAM (64/128 MiB fails).",
            "MacSurf v1.3.1 performs TLS 1.3 in-guest and triggers SheepSSL plain-relay "
            "(outcome=plain-relay why=modern-tls), distinct from UNMEASURED items lacking local media.",
        ),
    ),
    L8Workload(
        id="aura",
        title="Aura",
        upstream_ref="matjam/aura",
        kind="external-guest-binary",
        min_ram_mib=256,
        recommended_ram_mib=256,
        requires_audio=True,
        env_envvar="NS_E2E_L8_AURA_MEDIA",
        caveats=(
            "External guest application binary; remains UNMEASURED until local media is supplied.",
        ),
    ),
)

L8_WORKLOADS: dict[str, L8Workload] = {item.id: item for item in L8_CORPUS}


@dataclass(frozen=True)
class PreflightResult:
    """Result of validating profile compatibility and external media availability."""

    workload_id: str
    verdict: str
    reasons: tuple[str, ...]
    caveats: tuple[str, ...]
    media_path: str | None
    profile: str
    ram_mib: int
    rom: str
    vm_off: str | None
    tls_plain_relay_verified: bool

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


def inspect_profile_via_slot_boot(profile_name: str, slot_boot: Path = SLOT_BOOT) -> dict[str, str]:
    """Query ss-slot-boot.sh --print-resolved without launching an emulator."""
    if not slot_boot.is_file():
        raise RuntimeError(f"ss-slot-boot.sh not found: {slot_boot}")
    cmd: list[str] = []
    if not (slot_boot.stat().st_mode & 0o111):
        cmd.append(shutil.which("bash") or "/bin/bash")
    cmd += [str(slot_boot), "--print-resolved", "--profile", profile_name]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        raise RuntimeError(f"profile resolution failed for {profile_name!r}: {detail}")
    fields: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if "=" in line:
            key, val = line.split("=", 1)
            fields[key] = val
    return fields


def _resolve_media_path(workload: L8Workload, media_path: Path | str | None) -> Path | None:
    if media_path is not None:
        raw = str(media_path).strip()
        return Path(raw) if raw else None
    if workload.env_envvar:
        env_val = os.environ.get(workload.env_envvar, "").strip()
        if env_val:
            return Path(env_val)
    return None


def validate_profile_compatibility(
    workload: L8Workload,
    *,
    rom: str = "v02.28",
    ram_mib: int = 256,
    vm_off: str | None = "0",
    media_path: Path | str | None = None,
    profile: str | None = None,
    resolve_with_slot_boot: bool = False,
) -> PreflightResult:
    """Validate host profile constraints and external media availability.

    Incompatibility errors fail closed as INCOMPATIBLE before checking media
    presence, while absent external media fails closed as UNMEASURED.
    """
    selected_profile = profile or workload.default_profile
    reasons: list[str] = []
    caveats = list(workload.caveats)

    if not workload.external_only or workload.source_imported:
        reasons.append("L8 policy requires external guest binary/media only (no imported source)")

    if resolve_with_slot_boot:
        try:
            resolved = inspect_profile_via_slot_boot(selected_profile)
        except RuntimeError as exc:
            reasons.append(str(exc))
        else:
            assets = resolved.get("assets", "").split()
            if workload.required_rom == "v02.28" and SUPPORTED_ROM_ASSET not in assets:
                reasons.append(
                    f"profile {selected_profile!r} lacks required {SUPPORTED_ROM_ASSET} asset"
                )

    if rom != workload.required_rom:
        reasons.append(
            f"{workload.id} requires exact {workload.required_rom} ROM, got {rom!r}"
        )

    if ram_mib < workload.min_ram_mib:
        if workload.guest_size_mib:
            size_text = "/".join(str(v) for v in workload.guest_size_mib)
            reasons.append(
                f"{workload.id} SIZE resource requests {size_text} MB; requires at least "
                f"{workload.min_ram_mib} MiB guest RAM (256/512 MiB), got {ram_mib} MiB"
            )
        else:
            reasons.append(
                f"{workload.id} requires at least {workload.min_ram_mib} MiB guest RAM, "
                f"got {ram_mib} MiB"
            )

    if workload.requires_vm_guest_controlled:
        vm_norm = "" if vm_off is None else str(vm_off).strip()
        if vm_norm not in ("", "0"):
            reasons.append(
                f"{workload.id} requires guest-controlled VM (NS_M18_GUEST_VM_OFF=0 or unset "
                f"in #3451 scope), got NS_M18_GUEST_VM_OFF={vm_norm}"
            )

    candidate = _resolve_media_path(workload, media_path)
    if workload.requires_bincue_cdda and candidate is not None:
        if candidate.suffix.lower() in UNSUPPORTED_BINCUE_SUFFIXES:
            reasons.append(
                f"{workload.id} cannot load {candidate.suffix.lower()} media: missing BINCUE "
                "CD-DA parser (native ATAPI accepts 2048-byte ISO only)"
            )

    if reasons:
        return PreflightResult(
            workload_id=workload.id,
            verdict="INCOMPATIBLE",
            reasons=tuple(reasons),
            caveats=tuple(caveats),
            media_path=str(candidate) if candidate is not None else None,
            profile=selected_profile,
            ram_mib=ram_mib,
            rom=rom,
            vm_off=vm_off,
            tls_plain_relay_verified=workload.tls_plain_relay_verified,
        )

    if candidate is None or not candidate.exists():
        env_hint = f" or set {workload.env_envvar}" if workload.env_envvar else ""
        return PreflightResult(
            workload_id=workload.id,
            verdict="UNMEASURED",
            reasons=(
                f"external guest media absent or not found on disk (supply --media{env_hint})",
            ),
            caveats=tuple(caveats),
            media_path=str(candidate) if candidate is not None else None,
            profile=selected_profile,
            ram_mib=ram_mib,
            rom=rom,
            vm_off=vm_off,
            tls_plain_relay_verified=workload.tls_plain_relay_verified,
        )

    return PreflightResult(
        workload_id=workload.id,
        verdict="READY",
        reasons=(),
        caveats=tuple(caveats),
        media_path=str(candidate),
        profile=selected_profile,
        ram_mib=ram_mib,
        rom=rom,
        vm_off=vm_off,
        tls_plain_relay_verified=workload.tls_plain_relay_verified,
    )


def partition_corpus_status(
    corpus: Iterable[L8Workload] = L8_CORPUS,
    media_overrides: Mapping[str, Path | str] | None = None,
) -> dict[str, list[str]]:
    """Separate verified TLS 1.3 plain-relay status from items unmeasured locally."""
    overrides = media_overrides or {}
    verified_tls: list[str] = []
    unmeasured_local: list[str] = []
    ready_local: list[str] = []
    for wl in corpus:
        if wl.tls_plain_relay_verified:
            verified_tls.append(wl.id)
        res = validate_profile_compatibility(
            wl,
            ram_mib=wl.recommended_ram_mib,
            media_path=overrides.get(wl.id),
        )
        if res.verdict == "READY":
            ready_local.append(wl.id)
        else:
            unmeasured_local.append(wl.id)
    return {
        "verified_tls_plain_relay": verified_tls,
        "unmeasured_without_local_media": unmeasured_local,
        "ready_local": ready_local,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="L8 external guest workload corpus manifest and compatibility preflight."
    )
    parser.add_argument("--list", action="store_true", help="List registered L8 workloads.")
    parser.add_argument("--check", action="store_true", help="Validate one workload configuration.")
    parser.add_argument("--workload", help="Workload id (with --check).")
    parser.add_argument("--media", help="Path to external guest disk/ISO/binary media.")
    parser.add_argument("--rom", default="v02.28", help="Target ROM family (default: v02.28).")
    parser.add_argument("--ram-mib", type=int, default=256, help="Guest RAM size in MiB.")
    parser.add_argument("--vm-off", default="0", help="NS_M18_GUEST_VM_OFF setting (default: 0).")
    parser.add_argument("--profile", default=None, help="Override boot profile name.")
    parser.add_argument(
        "--resolve-profile",
        action="store_true",
        help="Resolve --profile through ss-slot-boot.sh --print-resolved.",
    )
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    args = parser.parse_args(argv)

    if args.list or not args.check:
        if args.json:
            payload = {
                "workloads": [asdict(item) for item in L8_CORPUS],
                "summary": partition_corpus_status(),
            }
            print(json.dumps(payload, indent=2))
        else:
            for item in L8_CORPUS:
                tls_tag = " [tls13-plain-relay]" if item.tls_plain_relay_verified else ""
                print(f"{item.id:22s} {item.kind:27s} {item.upstream_ref}{tls_tag}")
        return 0

    if not args.workload or args.workload not in L8_WORKLOADS:
        print(f"L8: unknown workload {args.workload!r}", file=sys.stderr)
        return 2

    wl = L8_WORKLOADS[args.workload]
    result = validate_profile_compatibility(
        wl,
        rom=args.rom,
        ram_mib=args.ram_mib,
        vm_off=args.vm_off,
        media_path=args.media,
        profile=args.profile,
        resolve_with_slot_boot=args.resolve_profile,
    )
    if args.json:
        print(json.dumps(result.to_dict(), indent=2))
    else:
        detail = "; ".join(result.reasons) if result.reasons else "ok"
        print(f"L8 {result.workload_id}: {result.verdict} ({detail})")
    if result.verdict == "READY":
        return 0
    if result.verdict == "UNMEASURED":
        return 3
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
